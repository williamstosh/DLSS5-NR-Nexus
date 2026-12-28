/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "temporal/frayxel_stream.hpp"

// The game owns this Streamline presenter. Keep the Frayxel producer on its
// observed evaluation device/queue and never create a second swapchain.
namespace native_game_frayxel {
using Microsoft::WRL::ComPtr;
namespace producer = temporal_backend::frayxel;
namespace sl_output = temporal_backend::standalone_xefg::streamline;

// Streamline documents this COM query specifically for third-party SDKs
// which receive its proxies (Programming Guide 搂5.3). It queries the actual
// object, not a guessed game/private interposer module. The returned base is
// borrowed here from the caller's still-live face.
inline IUnknown* NativeFace(IUnknown* object) noexcept {
  static constexpr GUID streamline_base = {
      0xADEC44E2, 0x61F0, 0x45C3, {0xAD, 0x9F, 0x1B, 0x37, 0x37, 0x92, 0x84, 0xFF}};
  if (!object) return nullptr;
  for (;;) {
    auto* original = object;
    renodx::utils::directx::NativeFromReShadeProxy(&object);
    IUnknown* base = nullptr;
    if (SUCCEEDED(object->QueryInterface(streamline_base, reinterpret_cast<void**>(&base))) && base) {
      object = base;
      base->Release();
    }
    if (object == original) return object;
  }
}

inline bool SameDeviceFace(ID3D12Device* first, ID3D12Device* second) noexcept {
  return renodx::utils::directx::SameNativeObject(NativeFace(first), NativeFace(second));
}

inline bool OnDevice(ID3D12DeviceChild* object, ID3D12Device* device) noexcept {
  if (!object) return false;
  ComPtr<ID3D12Device> owner;
  auto* native = static_cast<ID3D12DeviceChild*>(NativeFace(object));
  return SUCCEEDED(native->GetDevice(IID_PPV_ARGS(&owner))) && SameDeviceFace(owner.Get(), device);
}

struct Phase {
  std::shared_ptr<submission::RecordingStatus> recording;
};
enum class PhaseSettlement { WAITING, DISCARDED, SUBMITTED };
constexpr PhaseSettlement SettlePhase(bool closed, bool submitted, submission::SubmissionProofState proof) {
  if (proof == submission::SubmissionProofState::kComplete || proof == submission::SubmissionProofState::kInFlight) {
    return PhaseSettlement::SUBMITTED;
  }
  return closed && !submitted ? PhaseSettlement::DISCARDED : PhaseSettlement::WAITING;
}
constexpr bool CanDiscardSdkRecording(PhaseSettlement first, bool all_recordings_retired, bool later_gpu_complete) {
  return first == PhaseSettlement::DISCARDED && all_recordings_retired && later_gpu_complete;
}
struct FrameIntent {
  bool reset = false;
  bool rendering = true;
  bool enable_interp = true;

  constexpr bool HistoryEligible() const noexcept { return rendering && enable_interp; }
  constexpr bool ResetHistory() const noexcept { return reset || !HistoryEligible(); }
};

inline FrameIntent ReadFrameIntent(const NVSDK_NGX_Parameter* parameters) {
  // NGX callers may supply these as signed or unsigned integers.
  const auto flag = [parameters](const char* key, uint32_t fallback) {
    uint32_t value = fallback;
    if (NVSDK_NGX_SUCCEED(parameters->Get(key, &value))) return value != 0;
    int signed_value = 0;
    if (NVSDK_NGX_SUCCEED(parameters->Get(key, &signed_value))) return signed_value != 0;
    return fallback != 0;
  };
  return {.reset = flag(NVSDK_NGX_DLSSG_Parameter_Reset, 0),
          .rendering = !flag(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0),
          .enable_interp = flag("DLSSG.EnableInterp", 1)};
}

// When NGX provides a real backbuffer frame number, a gap cannot be
// interpolated as an adjacent pair. Zero is the SDK's missing-ID case.
constexpr bool FrameIdGap(uint64_t previous, uint64_t current) noexcept {
  return previous && current && current != previous + 1;
}

// Native NGX can expose a genuine independent game HUD. Keep the same
// source snapshots until the actual evaluator lists have retired; the
// generated result must never read a later phase's recycled game texture.
struct HudSlot {
  enum Input { CLEAN, ORIGINAL_B, ORIGINAL_H, ALPHA, INPUT_COUNT };
  std::array<ComPtr<ID3D12Resource>, INPUT_COUNT> color;
  std::array<ComPtr<ID3D12Resource>, 5> composed;
};

struct Group {
  output_framerate::OutputIdentity output;
  uint64_t epoch = 0, sequence = 0, frame_id = 0, real_ordinal = 0;
  const void* source = nullptr;
  native_game_xefg::Region base_region;
  ComPtr<ID3D12Resource> crop;
  std::shared_ptr<HudSlot> hud;
  bool hud_separate = false, alpha_plane = false;
  uint32_t count = 0, expected = 1;
  bool producing = false, generated = false, failed = false, reset = false, passthrough = false;
  FrameIntent intent;
  bool history_eligible = true, frame_id_gap = false;
  std::array<Phase, 5> phases;

  void ObserveIntent(uint32_t phase, FrameIntent observed, uint64_t history_frame_id) noexcept {
    if (phase == 1) {
      intent = observed;
      history_eligible = observed.HistoryEligible();
      frame_id_gap = FrameIdGap(history_frame_id, frame_id);
    } else {
      // The first Evaluate may already have recorded its batch. A reset seen
      // on a later phase must not make that old-history input a valid seed.
      if (observed.ResetHistory() && !reset) history_eligible = false;
      intent.reset |= observed.reset;
      intent.rendering &= observed.rendering;
      intent.enable_interp &= observed.enable_interp;
      history_eligible &= observed.HistoryEligible();
    }
    reset |= observed.ResetHistory() || frame_id_gap;
  }

  void ObserveHudDomain(bool prior_history, bool prior_separate_hud) noexcept {
    // Clean and baked endpoints are not compatible history pairs.
    reset |= prior_history && prior_separate_hud != hud_separate;
  }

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
  uint64_t join_value = 0, real_ordinal = 0, history_frame_id = 0;
  ComPtr<ID3D12Resource> disable;
  std::array<ComPtr<ID3D12Resource>, 3> crops;
  std::array<std::shared_ptr<HudSlot>, 3> hud_slots;
  bool history_separate_hud = false;
  std::optional<native_game_xefg::Region> history_region;
  std::unique_ptr<producer::Stream> stream;
  std::shared_ptr<Group> current, pending;
  std::vector<std::shared_ptr<Group>> observed;
  output_framerate::OutputIdentity confirmed_output;
  uint64_t confirmed_epoch = 0, confirmed_sequence = 0;
  uint32_t confirmed_multiplier = 0;
  int64_t confirmed_ns = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  output_framerate::OutputIdentity hdr_observed_output;
  DXGI_FORMAT hdr_observed_input = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT hdr_observed_interpolated = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT hdr_observed_real = DXGI_FORMAT_UNKNOWN;
  reshade::api::color_space hdr_observed_space{};
#endif

  // The real ordinal is unique even if a repeated phase one shares the
  // physical Present sequence. Once a new source is selected or declined,
  // an older pending group may retire its resources but cannot claim it.
  void AdvanceReceipt(uint64_t ordinal) noexcept {
    confirmed_sequence = (std::max)(confirmed_sequence, ordinal);
    confirmed_multiplier = 0;
  }

  bool ConfirmReceipt(const Group& group, int64_t now) noexcept {
    if (group.real_ordinal != confirmed_sequence) return false;
    confirmed_output = group.output;
    confirmed_epoch = group.epoch;
    confirmed_multiplier = group.count + 1;
    confirmed_ns = now;
    return true;
  }
};

inline void PrepareNativeHud(ID3D12GraphicsCommandList* list, Session& s, Group& group,
    const NVSDK_NGX_Parameter* parameters, const NativePreFgBindings& prepared,
    ID3D12Resource* base, ID3D12Resource* interpolated, ID3D12Resource* real,
    const native_game_xefg::Region& window) {
  // The final B includes the game's UI. Real NGX H and A, if available,
  // permit exact recomposition, including translucent ink over moving
  // backgrounds. Use original B/H for the residual and the NR-edited
  // H for generation, like the native XeSS path.
  using namespace native_game_xefg;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  const auto src = base->GetDesc();
  const auto compatible = [&](const D3D12_RESOURCE_DESC& desc) {
    return SimpleTexture(desc) && temporal_backend::fg_ui_composition::FormatFamily(src.Format)
        == temporal_backend::fg_ui_composition::FormatFamily(desc.Format);
  };
  const bool separate_real = real && !renodx::utils::directx::SameNativeObject(real, base);
  const auto format = ConcreteResourceFormat(src.Format);
  const bool texture_output = format == DXGI_FORMAT_R8G8B8A8_UNORM
      || format == DXGI_FORMAT_R10G10B10A2_UNORM || format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  auto* clean = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess);
  auto* original_base = (prepared.original_backbuffer ? prepared.original_backbuffer.Get() : base);
  auto* original_clean = (prepared.inputs[0].original ? prepared.inputs[0].original.Get() : clean);
  constexpr std::array hudless_fields{NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectHeight};
  constexpr std::array ui_fields{NVSDK_NGX_DLSSG_Parameter_UISubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_UISubrectBaseY, NVSDK_NGX_DLSSG_Parameter_UISubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_UISubrectHeight};
  constexpr std::array alpha_fields{NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectHeight};
  auto* alpha = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UIAlpha);
  const bool alpha_plane = alpha != nullptr;
  if (!alpha) {
    alpha = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UI);
  }
  const auto clean_window = clean ? ColourRegion(parameters, clean->GetDesc(), src, window, hudless_fields) : std::nullopt;
  const auto original_h = original_clean ? ColourRegion(parameters, original_clean->GetDesc(), src, window, hudless_fields) : std::nullopt;
  const auto original_b = (prepared.original_backbuffer && prepared.backbuffer_region == window
      ? Region{0, 0, window.width, window.height} : window);
  const auto alpha_window = alpha ? ColourRegion(parameters, alpha->GetDesc(), src, window,
                                                alpha_plane ? alpha_fields : ui_fields) : std::nullopt;
  const auto alpha_format = alpha ? CodecViewFormat(ConcreteResourceFormat(alpha->GetDesc().Format)) : DXGI_FORMAT_UNKNOWN;
  const bool scalar_alpha = alpha_format == DXGI_FORMAT_R8_UNORM || alpha_format == DXGI_FORMAT_R16_UNORM
      || alpha_format == DXGI_FORMAT_R16_FLOAT || alpha_format == DXGI_FORMAT_R32_FLOAT;
  const bool rgba_alpha = alpha_format == DXGI_FORMAT_A8_UNORM || alpha_format == DXGI_FORMAT_R8G8B8A8_UNORM
      || alpha_format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
      || alpha_format == DXGI_FORMAT_B8G8R8A8_UNORM || alpha_format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
      || alpha_format == DXGI_FORMAT_R10G10B10A2_UNORM || alpha_format == DXGI_FORMAT_R16G16B16A16_FLOAT
      || alpha_format == DXGI_FORMAT_R16G16B16A16_UNORM || alpha_format == DXGI_FORMAT_R32G32B32A32_FLOAT;
  const std::array hud_sources{clean, original_base, original_clean, alpha};
  const bool native_hud = texture_output && clean && original_clean && alpha && clean_window && original_h && alpha_window
      && (rgba_alpha || (alpha_plane && scalar_alpha))
      && !renodx::utils::directx::SameNativeObject(clean, base)
      && !renodx::utils::directx::SameNativeObject(original_clean, original_base)
      && compatible(clean->GetDesc()) && compatible(original_clean->GetDesc()) && compatible(original_base->GetDesc())
      && SubrectFits(original_b.x, original_b.y, original_b.width, original_b.height, original_base->GetDesc())
      && SimpleTexture(alpha->GetDesc())
      && std::ranges::all_of(hud_sources, [&](auto* image) { return OnDevice(image, s.device.Get()); })
      && !SnapshotAliasesCallerOutput(hud_sources, renodx::utils::directx::NativeIdentity(interpolated),
            separate_real ? renodx::utils::directx::NativeIdentity(real) : nullptr);
  if (native_hud) {
    const auto slot = std::ranges::find_if(s.hud_slots, [](const auto& candidate) {
      return !candidate || candidate.use_count() == 1;
    });
    if (slot != s.hud_slots.end()) {
      if (!*slot) {
        *slot = std::make_shared<HudSlot>();
      }
      group.hud = *slot;
      const auto snapshot = [&](ID3D12Resource* resource, const Region& area, HudSlot::Input index) {
        return CopyInput(list, s.device.Get(), resource, read, std::addressof(group.hud->color[index]), false, &area
#if defined(NR_NEXUS_DEV_CONTROL)
            , nullptr
#endif
            );
      };
      auto& old_h = group.hud->color[HudSlot::ORIGINAL_H];
      auto& model_h = group.hud->color[HudSlot::CLEAN];
      if (old_h.Get() == model_h.Get()) {
        old_h.Reset();
      }
      group.hud_separate = snapshot(clean, *clean_window, HudSlot::CLEAN)
          && snapshot(original_base, original_b, HudSlot::ORIGINAL_B)
          && snapshot(alpha, *alpha_window, HudSlot::ALPHA);
      if (group.hud_separate) {
        if (renodx::utils::directx::SameNativeObject(clean, original_clean) && *clean_window == *original_h) {
          old_h = model_h;
        } else {
          group.hud_separate = snapshot(original_clean, *original_h, HudSlot::ORIGINAL_H);
        }
      }
      group.alpha_plane = alpha_plane;
    }
  }
}

inline sl_output::PhaseOutput ComposeNativeHud(ID3D12GraphicsCommandList* list, Session& s, Group& group,
    const NVSDK_NGX_Parameter* parameters, DXGI_FORMAT source_format,
    const native_game_xefg::Region& window, const native_game_xefg::Region& output_window,
    ID3D12Resource* interpolated, uint32_t phase, sl_output::PhaseOutput image) {
  const native_game_xefg::Region compact{0, 0, window.width, window.height};
  using namespace native_game_xefg;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  const auto format = ConcreteResourceFormat(source_format);
  const auto dst = interpolated->GetDesc();
  auto* composed = interpolated;
  // A regional NGX target may be larger than the model output. Use
  // a separately retired scratch per phase, preserving surrounding B.
  if (output_window != FullRegion(dst) || dst.Format != format
      || !(dst.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) {
    auto& scratch = group.hud->composed[phase - 1];
    if (scratch) {
      const auto desc = scratch->GetDesc();
      if (desc.Width != compact.width || desc.Height != compact.height || desc.Format != format) {
        scratch.Reset();
      }
    }
    if (!scratch) {
      ID3D12Resource* resource = nullptr;
      if (CreateScratchTexture(s.device.Get(), compact.width, compact.height, format,
              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, write, &resource, L"" NR_NEXUS_NAME " Frayxel native UI")) {
        scratch.Attach(resource);
      }
    }
    composed = scratch.Get();
  }
  if (composed && !image.footprint) {
    const auto& original_b = group.hud->color[HudSlot::ORIGINAL_B];
    const auto& original_h = group.hud->color[HudSlot::ORIGINAL_H];
    const NativeFgUiWindow layer{group.hud->color[HudSlot::ALPHA].Get(), compact, group.alpha_plane};
    const NativeFgCompositeTarget target{composed, write};
    Transition(list, image.image, image.state, read);
    submission::TrackUse(list, original_b.Get());
    submission::TrackUse(list, original_h.Get());
    submission::TrackUse(list, layer.resource);
    submission::TrackUse(list, image.image);
    submission::TrackUse(list, composed);
    const auto composited = ComposePresentPreFg(list, parameters, original_b.Get(), original_h.Get(),
        original_b->GetDesc(), read, image.image, &layer, &target);
    Transition(list, image.image, read, image.state);
    if (composited == 0) {
      image = {.image = composed, .state = write};
    } else {
      group.failed = true;
      image = {};
    }
  } else {
    group.failed = true;
    image = {};
  }
  return image;
}

inline std::unordered_map<const NVSDK_NGX_Handle*, std::unique_ptr<Session>> sessions;
inline auto& retiring = *new std::vector<std::unique_ptr<Session>>;

inline void InvalidateReceipt(const NVSDK_NGX_Handle* handle) {
  if (const auto found = sessions.find(handle); found != sessions.end()) {
    auto& s = *found->second;
    s.AdvanceReceipt(s.real_ordinal + 1);
  }
}

inline ComPtr<ID3D12CommandQueue> QueueForReceipt(ID3D12Fence* fence, ID3D12Device* device) {
  std::shared_lock lock(queue_completion_mutex);
  for (const auto& [queue, tracker] : queue_completions) {
    if (tracker.fence != fence) continue;
    if (OnDevice(queue, device)) {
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
  uint32_t submitted_count = 0;
  PhaseSettlement first = PhaseSettlement::WAITING;
  bool later_gpu_complete = true;
  for (uint32_t i = 0; i < received; ++i) {
    const auto& phase = group->phases[i];
    if (!phase.recording) return false;
    auto proof = submission::NativeRecordingReceipt(*phase.recording, &phase);
    const auto settlement = SettlePhase(phase.recording->closed.load(), phase.recording->submitted.load(), proof.state);
    if (i == 0) { first = settlement; }
    if (settlement == PhaseSettlement::WAITING) return false;
    if (settlement == PhaseSettlement::DISCARDED) {
      accepted = false;
      continue;
    }
    if (i != 0) { later_gpu_complete &= proof.state == submission::SubmissionProofState::kComplete; }
    proofs[submitted_count++] = std::move(proof);
  }
  if (group->producing && s.stream && first == PhaseSettlement::DISCARDED) {
    if (!CanDiscardSdkRecording(first, Group::Retired(group.get()), later_gpu_complete)) return false;
    // The SDK history was never executed. Cancel the unsubmitted slot and
    // recover on the next real frame instead of reporting a fake GPU fence.
    if (!s.stream->DiscardUnsubmitted()) return false;
    s.history_region.reset();
    s.history_frame_id = 0;
    if (group->real_ordinal == s.confirmed_sequence) { s.confirmed_multiplier = 0; }
    return true;
  }
  if (submitted_count == 0) return !group->producing;
  auto* first_fence = proofs.front().fence.fence;
  if (!s.queue) {
    s.queue = QueueForReceipt(first_fence, s.device.Get());
    if (!s.queue) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "FrayxelNativeQueue", TraceLoggingLevel(5),
          TraceLoggingUInt64(group->output.swapchain, "Output"), TraceLoggingPointer(s.queue.Get(), "Queue"),
          TraceLoggingPointer(first_fence, "ProducerFence"), TraceLoggingUInt64(proofs.front().value, "Value"));
    }
#endif
  }
  // For the ordinary case all phases share one real evaluator completion
  // fence. For split recordings, join their already-forwarded Signals.
  ID3D12Fence* fence = first_fence;
  uint64_t value = 0;
  bool mixed = false;
  for (uint32_t i = 0; i < submitted_count; ++i) {
    mixed |= proofs[i].fence.fence != fence;
    value = std::max(value, proofs[i].value);
  }
  if (group->producing && s.stream) {
    if (mixed) {
      if (!s.join && FAILED(s.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&s.join)))) return false;
      for (uint32_t i = 0; i < submitted_count; ++i) {
        if (FAILED(s.queue->Wait(proofs[i].fence.fence, proofs[i].value))) return false;
      }
      if (FAILED(s.queue->Signal(s.join.Get(), ++s.join_value))) return false;
      fence = s.join.Get();
      value = s.join_value;
    }
    const bool history_accepted = accepted && !group->failed && group->history_eligible && s.stream->Recorded();
    if (!s.stream->End(fence, value, history_accepted, group, &Group::Retired)) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "FrayxelNativeGroup", TraceLoggingLevel(5),
          TraceLoggingPointer(s.stream.get(), "Producer"),
          TraceLoggingUInt64(group->output.swapchain, "Output"), TraceLoggingUInt64(group->epoch, "Epoch"),
          TraceLoggingUInt64(group->sequence, "Sequence"), TraceLoggingUInt64(group->frame_id, "FrameId"),
          TraceLoggingUInt32(group->count, "RequestedPhases"), TraceLoggingUInt32(submitted_count, "SubmittedPhases"),
          TraceLoggingBool(accepted && !group->failed, "Accepted"), TraceLoggingBool(group->generated, "Generated"),
          TraceLoggingBool(group->hud_separate, "SeparatedGameUi"),
          TraceLoggingBool(group->intent.reset, "NgxReset"),
          TraceLoggingBool(!group->intent.rendering, "NotRenderingGameFrames"),
          TraceLoggingBool(group->intent.enable_interp, "EnableInterp"),
          TraceLoggingBool(group->reset, "Reset"), TraceLoggingBool(group->history_eligible, "HistoryEligible"),
          TraceLoggingBool(history_accepted, "HistoryAccepted"), TraceLoggingBool(group->frame_id_gap, "FrameIdGap"),
          TraceLoggingPointer(fence, "CompletionFence"), TraceLoggingUInt64(value, "CompletionValue"));
    }
#endif
    if (history_accepted) {
      s.history_region = group->base_region;
      s.history_separate_hud = group->hud_separate;
      s.history_frame_id = group->frame_id;
    } else {
      s.history_region.reset();
      s.history_frame_id = 0;
    }
    if (history_accepted && group->generated && s.ConfirmReceipt(*group, SteadyNowNs())) {
      static std::atomic_bool logged{false};
      if (!logged.exchange(true)) {
        LogPresent(reshade::log::level::info, "original Streamline output: Frayxel recorded all requested phases on the game evaluator");
      }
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
  native_game_xefg::ReleaseClaims(handle);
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
  const auto* claim = native_game_xefg::FindClaim(present.application_output);
  if (!claim) return {};
  const auto found = sessions.find(claim->feature);
  if (found == sessions.end() || !found->second->stream || !found->second->current
      || found->second->current->output != present.application_output) return {};
  return found->second->stream->Capacity();
}
inline std::optional<uint32_t> RecordedMultiplier(const PresentStream& present,
    uint64_t epoch, int64_t now) {
  const auto* claim = native_game_xefg::FindClaim(present.application_output);
  if (!claim) return {};
  const auto found = sessions.find(claim->feature);
  if (found == sessions.end() || !epoch) return {};
  auto& s = *found->second;
  Collect(s);
  now = (std::max)(now, SteadyNowNs());
  if (!s.confirmed_multiplier || s.confirmed_output != present.application_output
      || s.confirmed_epoch != epoch || now < s.confirmed_ns || now - s.confirmed_ns >= 750'000'000) return {};
  return s.confirmed_multiplier;
}

// Called by the game's existing NGX evaluator. The initial unmodified
// evaluation supplies its true recording queue; only subsequent positively
// associated requests enter the external producer.
inline std::optional<NVSDK_NGX_Result> Evaluate(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters, const NativePreFgBindings& prepared,
    const void* source_identity, output_framerate::OutputIdentity output,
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
  if (!entry) {
    entry = std::make_unique<Session>();
    entry->device = static_cast<ID3D12Device*>(NativeFace(device.Get()));
  }
  auto& s = *entry;
  if (!SameDeviceFace(s.device.Get(), device.Get())) return {};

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
    // The physical Present sequence also counts generated presents. Keep it
    // for display attribution; advance temporal history once per real input.
    group.sequence = source.application_sequence;
    group.real_ordinal = ++s.real_ordinal;
    group.frame_id = frame_id;
    group.source = source_identity;
    group.count = count;
    s.AdvanceReceipt(group.real_ordinal);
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
              &NativeFace)) s.stream = std::move(renderer);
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
  using namespace native_game_xefg;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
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
  const auto src = base ? base->GetDesc() : D3D12_RESOURCE_DESC{};
  const auto dst = interpolated ? interpolated->GetDesc() : D3D12_RESOURCE_DESC{};
#if defined(NR_NEXUS_DEV_CONTROL)
  if (hdr::Requested() && phase == 1 && base && interpolated) {
    const auto real_desc = real ? real->GetDesc() : D3D12_RESOURCE_DESC{};
    const auto space = source.temporal_application_color_space;
    // Describe actual borrowed SDK resources once per output/format transition,
    // without executing, copying, waiting or retaining any extra GPU resource.
    if (s.hdr_observed_output != output || s.hdr_observed_input != src.Format
        || s.hdr_observed_interpolated != dst.Format || s.hdr_observed_real != real_desc.Format
        || s.hdr_observed_space != space) {
      s.hdr_observed_output = output;
      s.hdr_observed_input = src.Format;
      s.hdr_observed_interpolated = dst.Format;
      s.hdr_observed_real = real_desc.Format;
      s.hdr_observed_space = space;
      GuardHook([&] {
        std::ostringstream evidence;
        evidence << "native SL HDR evaluator: output=" << output.swapchain << '/' << output.generation
                 << " native=" << output_framerate::NativeSwapchain(output, true)
                 << " device=" << output.device << " queue=" << s.queue.Get()
                 << " frame=" << frame_id << " sequence=" << group.sequence << " epoch=" << epoch
                 << " requested_phases=" << count << " source_space=" << static_cast<uint32_t>(space)
                 << " input=" << base << ':' << src.Format << ':' << src.Width << 'x' << src.Height
                 << " interpolated=" << interpolated << ':' << dst.Format << ':' << dst.Width << 'x' << dst.Height
                 << " real=" << real << ':' << real_desc.Format << ':' << real_desc.Width << 'x' << real_desc.Height;
        Log(reshade::log::level::info, evidence.str());
      });
    }
  }
#endif
  const auto base_full = FullRegion(src);
  const auto legacy = ReadRegion(parameters, src, legacy_region, base_full);
  const auto window = legacy ? ReadRegion(parameters, src, base_region, *legacy) : std::nullopt;
  const auto output_window = window ? OutputRegion(parameters, dst, *window, *legacy, interp_region) : std::nullopt;
  const auto real_window = real && window ? OutputRegion(parameters, real->GetDesc(), *window, *legacy, real_region) : std::nullopt;
  const auto compatible = [&](const D3D12_RESOURCE_DESC& desc) {
    return SimpleTexture(desc) && temporal_backend::fg_ui_composition::FormatFamily(src.Format)
        == temporal_backend::fg_ui_composition::FormatFamily(desc.Format);
  };
  const bool separate_real = real && base && !renodx::utils::directx::SameNativeObject(real, base);
  const bool only_inside = (GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_EvalFlags)
                            & NVSDK_NGX_DLSSG_EvalFlags_UpdateOnlyInsideExtents) != 0;
  const auto output_outside = window && output_window
      ? OutputOutsideRegion(base_full, *window, FullRegion(dst), *output_window, only_inside)
      : OutsideRegion::Unsupported;
  const auto real_outside = separate_real
      ? (window && real_window ? OutputOutsideRegion(base_full, *window, FullRegion(real->GetDesc()), *real_window, only_inside)
                              : OutsideRegion::Unsupported)
      : OutsideRegion::Unchanged;
  const auto delivery = ChoosePhaseColourDelivery(output_outside, real_outside, phase, flags != nullptr);
  const bool geometry = base && interpolated && window && output_window && compatible(dst)
      && OnDevice(base, s.device.Get()) && OnDevice(interpolated, s.device.Get())
      && (!real || OnDevice(real, s.device.Get())) && (!flags || OnDevice(flags, s.device.Get()))
      && !renodx::utils::directx::SameNativeObject(base, interpolated)
      && (!real || (!renodx::utils::directx::SameNativeObject(real, interpolated)
                    && real_window && compatible(real->GetDesc()) && (separate_real || *real_window == *window)))
      && (!flags || (flags->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && flags->GetDesc().Width >= sizeof(uint32_t)))
      && delivery != PhaseColourDelivery::Unsupported
      && (phase == 1 || group.base_region == *window);

  group.ObserveIntent(phase, ReadFrameIntent(parameters), s.history_frame_id);

  auto& marker = group.phases[phase - 1];
  marker.recording = submission::ObserveRecording(list, nullptr, true);
  if (!marker.recording) return group.producing ? failure : std::nullopt;
  submission::TrackUse(list, &marker, submission::UseKind::kProvider);
  ++group.expected;
  if (phase == 1 && geometry && s.stream && !s.pending && count <= s.stream->Capacity()) {
    group.base_region = *window;
    // A cropped game-owned viewport passes the actual image rectangle to
    // Frayxel. The reusable crop is owned until every borrowed read retires.
    if (*window != base_full) {
      auto slot = std::ranges::find_if(s.crops, [](const auto& image) {
        return !image || submission::ResourceReleasable(image.Get());
      });
      if (slot == s.crops.end()) return {};
      if (*slot) {
        const auto desc = (*slot)->GetDesc();
        if (desc.Width != window->width || desc.Height != window->height || desc.Format != src.Format) slot->Reset();
      }
      if (!*slot) {
        ID3D12Resource* image = nullptr;
        if (!CreateScratchTexture(s.device.Get(), window->width, window->height, src.Format, D3D12_RESOURCE_FLAG_NONE,
                read, &image, L"" NR_NEXUS_NAME " Frayxel viewport")) return {};
        slot->Attach(image);
      }
      group.crop = *slot;
    }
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
        group.reset |= source.temporal_game_reset
            || !s.history_region || *s.history_region != *window;
        group.producing = s.stream->Begin(epoch, group.sequence, source.application_time_ns, space, group.reset, true,
            group.real_ordinal, independent_frayxel_hud_protection.load(std::memory_order_relaxed) != 0);
        group.generated = group.producing;
        if (group.producing) { s.pending = s.current; }
      }
    }
  }
  if (!group.producing || group.passthrough) return {};
  if (!geometry || (phase > 1 && !submission::DependOnRecorderWrite(list,
        *group.phases[0].recording, &group.phases[0]))) {
    group.failed = true;
    return failure;
  }
  if (phase == 1) {
    PrepareNativeHud(list, s, group, parameters, prepared, base, interpolated, real, *window);
    // A clean history and a baked history describe different pixels. Do
    // not interpolate across the appearance or loss of a real alpha layer.
    group.ObserveHudDomain(s.history_region.has_value(), s.history_separate_hud);
  }
  auto* input = (group.hud_separate ? group.hud->color[HudSlot::CLEAN].Get() : (group.crop ? group.crop.Get() : base));
  if (group.crop && !group.hud_separate) {
    submission::TrackUse(list, group.crop.Get());
    if (phase == 1) {
      fg_service::CopyColor(list, input, read, base, read, window->x, window->y, 0, 0, window->width, window->height);
    }
  }
  sl_output::PhaseOutput image;
  if (delivery == PhaseColourDelivery::Interpolate) {
    image = s.stream->Acquire({.list = list, .base = input, .output = interpolated,
        .count = count, .index = phase, .reset = group.reset});
    if (image.image && group.hud_separate) {
      image = ComposeNativeHud(list, s, group, parameters, src.Format, *window, *output_window,
                               interpolated, phase, image);
    }
  }
  // Some NGX callers omit the optional disable buffer. A first-phase
  // warmup can still seed our own history; the whole group remains native
  // until Frayxel has an actual image. Never mix later phases.
  if (!image.image && !flags) {
    group.generated = false;
    if (phase == 1) { group.passthrough = true; return {}; }
    group.failed = true;
    return failure;
  }
  const auto copy_base = [&](ID3D12Resource* target, const Region& region, OutsideRegion outside) {
    if (outside == OutsideRegion::CopyBase) {
      fg_service::CopyColor(list, target, write, base, read, 0, 0, 0, 0, base_full.width, base_full.height);
    } else {
      fg_service::CopyColor(list, target, write, base, read, window->x, window->y,
          region.x, region.y, region.width, region.height);
    }
  };
  if (delivery == PhaseColourDelivery::Interpolate) {
    if (!image.image) {
      copy_base(interpolated, *output_window, output_outside);
    } else if (image.image != interpolated) {
      if (output_outside == OutsideRegion::CopyBase) { copy_base(interpolated, *output_window, output_outside); }
      if (image.footprint) {
        submission::TrackUse(list, image.image);
        submission::TrackUse(list, interpolated);
        const D3D12_TEXTURE_COPY_LOCATION from{.pResource = image.image, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = *image.footprint};
        const D3D12_TEXTURE_COPY_LOCATION to{.pResource = interpolated, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        Transition(list, image.image, image.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(list, interpolated, write, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyTextureRegion(&to, output_window->x, output_window->y, 0, &from, nullptr);
        Transition(list, interpolated, D3D12_RESOURCE_STATE_COPY_DEST, write);
        Transition(list, image.image, D3D12_RESOURCE_STATE_COPY_SOURCE, image.state);
      } else {
        fg_service::CopyColor(list, interpolated, write, image.image, image.state, 0, 0,
            output_window->x, output_window->y, output_window->width, output_window->height);
      }
    }
  }
  if (separate_real) { copy_base(real, *real_window, real_outside); }
  if (flags) {
    submission::TrackUse(list, flags);
    submission::TrackUse(list, s.disable.Get());
    list->CopyBufferRegion(flags, 0, s.disable.Get(), image.image ? 0 : 4, sizeof(uint32_t));
  }
  group.generated &= image.image != nullptr;
  if (delivery == PhaseColourDelivery::Interpolate && image.image && ui::layer_view::ObserveWanted(ui::layer_view::Reader::FG)) {
    ComPtr<ID3D12Device> view_device;
    if (SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&view_device)))) {
      ui::layer_view::PublishColorOnlyDx12(reinterpret_cast<uintptr_t>(view_device.Get()), reinterpret_cast<uintptr_t>(handle),
          input, group.epoch, group.sequence, group.reset, window->width, window->height);
    }
  }
  return NVSDK_NGX_Result_Success;
}
}  // namespace native_game_frayxel
