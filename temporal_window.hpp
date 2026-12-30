/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

struct Dx11PresentColorTurn {
  reshade::api::command_queue* queue = nullptr;
  reshade::api::swapchain* swapchain = nullptr;
  int64_t application_started_ns = 0;
  bool auto_fallback = false;
};

// Both callbacks run inside the same application Present event.
static thread_local std::vector<Dx11PresentColorTurn> dx11_present_color_turns;


inline constexpr GUID kIndependentFrontendEngine{0x475616d1, 0xdddc, 0x491a, {0x85, 0xad, 0x19, 0x21, 0x55, 0x36, 0x8d, 0x13}};

inline constexpr GUID kIndependentFrontendMfgChoice{0x5b60ec69, 0xff1e, 0x4e6a, {0xa4, 0xac, 0x0a, 0x96, 0x66, 0x27, 0xbc, 0x19}};

inline constexpr GUID kRetiredStreamlineTrial{0xbf8f2e12, 0x934a, 0x4cd4, {0x91, 0x6b, 0xa9, 0xf0, 0x5e, 0xc2, 0x1b, 0x64}};

inline std::optional<fg_route_recommendation::RetiredStreamlineTrial> ReadRetiredStreamlineTrial(IDXGISwapChain* frontend) {
  fg_route_recommendation::RetiredStreamlineTrial receipt;
  UINT bytes = sizeof(receipt);
  return frontend && frontend->GetPrivateData(kRetiredStreamlineTrial, &bytes, &receipt) == S_OK && bytes == sizeof(receipt)
      ? std::optional(receipt) : std::nullopt;
}

inline std::optional<ui::independent_fg_panel::DlssMfgChoice> InstalledMfgChoice(IDXGISwapChain* frontend, uint32_t engine) {
  ui::independent_fg_panel::DlssMfgChoice value;
  UINT bytes = sizeof(value);
  return frontend && engine == kDlssMfgEngine
      && frontend->GetPrivateData(kIndependentFrontendMfgChoice, &bytes, &value) == S_OK && bytes == sizeof(value)
      && value.model < ui::independent_fg_panel::kDlssMfgModels.size() ? std::optional(value) : std::nullopt;
}

inline temporal_backend::dynamic_fg::Options ConfiguredXeFGDynamic() noexcept {
  return {.enabled = independent_xefg_dynamic.load(std::memory_order_relaxed) != 0,
          .maximum = independent_xefg_dynamic_maximum.load(std::memory_order_relaxed),
          .target_fps = independent_fg_dynamic_target_fps.load(std::memory_order_relaxed),
          .target_as_limit = independent_xefg_dynamic_target_limit.load(std::memory_order_relaxed) != 0};
}

inline fg_route_recommendation::Demand ReadFgRouteDemand(fg_route_recommendation::Algorithm algorithm) {
  thread_local uint64_t cached_revision = UINT64_MAX;
  thread_local std::array<fg_route_recommendation::Demand,
      static_cast<size_t>(fg_route_recommendation::Algorithm::FRAYXEL) + 1> demands{};
  if (cached_revision != fg_route_state.revision.load(std::memory_order_acquire)) {
    const std::shared_lock lock(fg_route_state.mutex);
    const auto& intent = fg_route_state.intent;
    for (size_t i = 0; i < demands.size(); ++i) {
      demands[i] = fg_route_demand::Read(fg_route_state.raw, intent.route,
          static_cast<fg_route_recommendation::Algorithm>(i)).demand;
    }
    cached_revision = intent.revision;
  }
  return demands[static_cast<size_t>(algorithm)];
}

struct InitialMfgPreferences {
  bool implicit_xess = false;
  bool fixed = false;
  bool dynamic = false;
  std::optional<uint32_t> pending_algorithm;
  fg_route_config::Route route;
  uint64_t revision = 0;
};

inline InitialMfgPreferences ReadInitialMfgPreferences() noexcept {
  thread_local uint64_t last = UINT64_MAX;
  thread_local InitialMfgPreferences preferences;
  const auto revision = fg_route_state.revision.load(std::memory_order_acquire);
  if (last != revision) {
    const std::shared_lock lock(fg_route_state.mutex);
    const auto& intent = fg_route_state.intent;
    preferences = {.implicit_xess = (!intent.pending_algorithm && intent.ImplicitXeSS()),
        .fixed = fg_route_state.raw.contains(ui::independent_fg_panel::kDlssMfgMultiplierKey),
        // Auto with no explicit rate also applies to an initially admitted Intel fallback.
        .dynamic = fg_route_state.raw.contains("NRDLSSMFGDynamic")
            || (intent.input == fg::input::Request::AUTO && fg_route_config::MfgRate(fg_route_state.raw).implicit_auto),
        .pending_algorithm = intent.pending_algorithm, .route = intent.route, .revision = intent.revision};
    last = intent.revision;
  }
  return preferences;
}

inline temporal_backend::standalone_xefg::Settings RequestedStandaloneXeFGSettings(bool initial = false,
    const temporal_backend::standalone_xefg_present::InitialRate* window_rate = nullptr) noexcept {
  using temporal_backend::standalone_xefg::PacingMode;
  auto dynamic = ConfiguredXeFGDynamic();
  auto interpolations = ui::independent_fg_panel::NormalizeSavedXeFGInterpolationCount(
      xefg_interpolations.load(std::memory_order_relaxed));
  if (window_rate && window_rate->epochs[0] == xefg_rate_edit_epochs[0].load(std::memory_order_acquire)) {
    interpolations = window_rate->interpolations;
    dynamic.enabled = window_rate->dynamic.enabled;
    if (window_rate->epochs[1] == xefg_rate_edit_epochs[1].load(std::memory_order_acquire)) {
      dynamic.maximum = window_rate->dynamic.maximum;
    }
    if (window_rate->epochs[2] == xefg_rate_edit_epochs[2].load(std::memory_order_acquire)) {
      dynamic.target_fps = window_rate->dynamic.target_fps;
    }
  } else if (initial) {
    const auto preferences = ReadInitialMfgPreferences();
    if (preferences.implicit_xess && (preferences.fixed || preferences.dynamic)) {
      if (preferences.fixed) {
        interpolations = dlss_mfg_multiplier.load(std::memory_order_relaxed) - 1u;
      }
      const auto requested = ReadDlssMfgDynamic();
      dynamic.enabled = requested.enabled;
      if (requested.enabled) {
        if (requested.maximum) {
          dynamic.maximum = requested.maximum;
        }
        if (requested.target_fps) {
          dynamic.target_fps = requested.target_fps;
        }
      }
    }
  }
  const auto cap = ConfiguredIndependentFgOutputFps();
  const auto legacy = ConfiguredXeLLOutputFps();
  return {.interpolations = interpolations,
          .xell_minimum_interval_us = (legacy == 0 ? 0u : std::max(1u, 1'000'000u / legacy)),
          .pacing_mode = static_cast<PacingMode>(standalone_xefg_high_multiplier_pacing.load(std::memory_order_relaxed)),
          .output_fps = cap, .dynamic = dynamic};
}

inline fg_route_recommendation::RouteCapabilities ReadFgRouteCapabilities(
    const ui::independent_fg_panel::Runtime& actual, fg_route_recommendation::Algorithm algorithm,
    uint64_t pending_revision = 0) {
  namespace panel = ui::independent_fg_panel;
  using namespace fg_route_recommendation;
  using Api = panel::Runtime::Api;
  RouteCapabilities caps;
  if (!actual.current_output || actual.route_api == Api::UNKNOWN) return caps;
  const auto unsupported = [](Reason reason) { return Capability{Support::UNSUPPORTED, reason}; };
  const auto confirmed = [](uint32_t max, Support dynamic) {
    return max != 0 ? Capability{Support::SUPPORTED, Reason::NONE, max, dynamic} : Capability{};
  };
  const auto input = fg::input::route.FactorySource();
  const bool dx12 = actual.route_api == Api::DX12;
  const auto model = algorithm == Algorithm::DLSS ? 0u : algorithm == Algorithm::VFG ? 2u : algorithm == Algorithm::FRAYXEL ? 3u : 1u;
  if (!panel::SupportsInputRoute(input, dx12, panel::Engine::NVIDIA_DLSS_MFG, model))
    caps.streamline = unsupported(Reason::INPUT);
  else if (actual.scrgb && !(dx12 && input == fg::input::Source::DLSS_G))
    caps.streamline = unsupported(Reason::FORMAT);
  else if (actual.nonnvidia)
    caps.streamline = unsupported(Reason::DEVICE_OR_RUNTIME);
  else caps.streamline = actual.StreamlineCapability(model);
  const bool fallback_owner = (algorithm == Algorithm::XESS && actual.owner == panel::Owner::NEXUS_XEFG
      && actual.installed_engine == panel::Engine::INTEL_XEFG)
      || (algorithm == Algorithm::VFG && actual.owner == panel::Owner::NEXUS_VFG
          && actual.installed_engine == panel::Engine::NVIDIA_VFG);
  if (caps.streamline.support == Support::UNKNOWN && fallback_owner && actual.retired_streamline_trial
      && actual.retired_streamline_trial->Matches(pending_revision, algorithm)) {
    caps.streamline = unsupported(actual.retired_streamline_trial->reason);
  }
  if (actual.route_api == Api::VULKAN) {
    caps.intel_sdk = caps.nexus = unsupported(Reason::WINDOW);
  } else if (!panel::SupportsInputRoute(input, dx12, algorithm == Algorithm::VFG
      ? panel::Engine::NVIDIA_VFG : panel::Engine::INTEL_XEFG)) {
    caps.intel_sdk = caps.nexus = unsupported(Reason::INPUT);
  } else if (algorithm == Algorithm::XESS && actual.owner == panel::Owner::NEXUS_XEFG) {
    caps.intel_sdk = confirmed(actual.intel_device_max, Support::SUPPORTED);
    caps.nexus = confirmed(actual.intel_receiver_max, Support::SUPPORTED);
  } else if (algorithm == Algorithm::VFG) {
    if (actual.nonnvidia) caps.nexus = unsupported(Reason::DEVICE_OR_RUNTIME);
    else if (actual.owner == panel::Owner::NEXUS_VFG && actual.vfg_loaded_model)
      caps.nexus = confirmed(panel::kMaxVfgMultiplier - 1, Support::SUPPORTED);
    else if (actual.installed_engine == panel::Engine::NVIDIA_VFG && actual.vfg_failure)
      caps.nexus = unsupported(*actual.vfg_failure == panel::VfgFailure::UNSUPPORTED_COLOR
          ? Reason::FORMAT : Reason::DEVICE_OR_RUNTIME);
  }
  if (input != fg::input::Source::NEXUS) caps.fsr = unsupported(Reason::INPUT);
  else if (actual.owner == panel::Owner::NEXUS_FSR) caps.fsr = confirmed(1, Support::UNSUPPORTED);
  if (actual.draining || (input == fg::input::Source::NEXUS && panel::IsExternalOwner(actual.owner)))
    caps.streamline = caps.intel_sdk = caps.nexus = caps.fsr = unsupported(Reason::WINDOW);
  return caps;
}

inline bool OtherFgOwnsTemporalOutput(const output_framerate::OutputIdentity& output) {
  const auto native_mode = output_framerate::NativeMode(output);
  return (native_mode && *native_mode != 0) || fg::xefg::Enabled(output) || NativeOwnsPresentOutput(output, nullptr);
}

inline bool IsFullDx11PreEffectsEvent(const reshade::api::rect* source,
    const reshade::api::rect* destination, uint32_t dirty_rect_count) noexcept {
  return source == nullptr && destination == nullptr && dirty_rect_count == 0;
}
struct PreEffectsXeFGDx11Attempt {
  reshade::api::swapchain* logical = nullptr;
  output_framerate::OutputIdentity output;
  uintptr_t application_color = 0;
  uint64_t epoch = 0, sequence = 0;
  bool share_with_nr = false;
  uint64_t partial_capture = 0;
  temporal_backend::Dx11PreEffectsLayer layer;
  bool layer_only = false;
  scene_feed::layer_rule::Sample layer_rule;
};

inline uintptr_t StandaloneDepthIdentity(uint64_t resource) {
  return resource == 0 ? 0 : reinterpret_cast<uintptr_t>(
      renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(resource)));
}

inline std::pair<FenceRef, uint64_t> StandaloneDx12GuideSubmission(const PresentGuideSet& capture) {
  if (capture.sr_recording == nullptr || !capture.sr_recording->commands_closed.load()
      || !capture.sr_recording->submitted.load() || capture.completed_multiple_queues) return {};
  // A private NR guide is not a claim on the game's final color.
  if ((!capture.OrdinaryGuideReader() || capture.native_copy_tail.sealed)
      && (!capture.observes_scene_writes || StandaloneSceneSuperseded(capture))) return {};
  if (capture.dx12_guide_read_required && (capture.dx12_guide_read == nullptr
      || !capture.dx12_guide_read->forwarded_with_receipt.load(std::memory_order_acquire))) return {};

  std::vector<std::pair<FenceRef, uint64_t>> receipts;
  const auto use = submission::UseSubmissionTokens(capture.marker, &receipts, capture.sr_recording.get(),
                                                   /*require_native_forward=*/true);
  if (use == submission::UseSubmission::kRetiredOnce) {
    receipts.emplace_back(capture.completed_fence, capture.completed_value);
  } else if (use != submission::UseSubmission::kTokens || !capture.completed_fence.empty()) {
    return {};
  }
  // A replay writes the same guide clones. A latest fence, even on the same
  // queue, cannot stand in for the one execution associated with the camera.
  if (receipts.size() != 1 || receipts.front().first.empty() || receipts.front().second == 0
      || receipts.front().first->GetCompletedValue() == UINT64_MAX) return {};
  return std::move(receipts.front());
}

// Called only by the actual NR / FG consumers, after selecting a unique
// source. The game's Wait identifies the ordered scene, but another signal
// can satisfy its value. Fence the captured private textures independently.
inline bool OrderStandaloneDx12GuideRead(const PresentGuideSet& capture, ID3D12CommandQueue* queue) {
  const auto& read = capture.dx12_guide_read;
  if (!read || !read->forwarded_with_receipt.load(std::memory_order_acquire) || !read->HasCurrentFrontend()
      || read->capture_serial != capture.serial || !queue || read->present_queue.Get() != queue) return false;
  if (read->producer_queue.Get() == queue || read->private_ordered) return true;
  if (!read->game_waited.load(std::memory_order_acquire)) return false;
  const auto [fence, value] = StandaloneDx12GuideSubmission(capture);
  if (!value || fence.empty()) return false;
  const auto completed = fence->GetCompletedValue();
  if (completed == UINT64_MAX || (completed < value && FAILED(queue->Wait(fence.fence, value)))) return false;
  read->private_ordered = true;
  return true;
}

inline bool HasSingleStandaloneSr(const PresentGuideSet& capture, const PresentStream& stream,
                                  uintptr_t application_buffer) {
  const auto owner = output_framerate::MatchPresentColorOwner(stream.application_output, application_buffer);
  if (!owner) return false;
  for (const auto& activity : stream.standalone_sr_activity) {
    const auto& observation = activity.observation;
    if (activity.d3d11 != capture.d3d11 || observation.owner != owner || observation.configuration != capture.sr_configuration
        || observation.returned_ns <= stream.standalone_source_begin_ns || observation.returned_ns > stream.application_time_ns) continue;
    // A later evaluation without readable guides can supersede the snapshot.
    // Earlier passes and a missing observation do not invalidate its inputs.
    if (observation.returned_ns > capture.captured_ns) return false;
  }
  return true;
}

// A marker can identify the exact SDK frame or contradict the submitted
// snapshot. Its absence is normal when a game does not use Reflex or FG.
inline output_framerate::NativeFrameMatch OrdinaryGuideFrame12(
    const PresentGuideSet& capture, const PresentStream& stream, ID3D12Resource* color) {
  using Match = output_framerate::NativeFrameMatch;
  if (!stream.OrdinarySrReader() || stream.temporal_fg_owner || !color) return Match::NONE;
  // Explicit viewport retirement withdraws the association. An outstanding
  // outer call can still reveal a conflict, but cannot confirm an SDK frame.
  if (!capture.ordinary_guide_frame) return capture.ordinary_streamline_sr ? Match::CONFLICT : Match::NONE;
  const auto backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color));
  const auto owner = stream.application_output;
  const auto& frame = *capture.ordinary_guide_frame;
  const auto bound = output_framerate::NativeViewportOutput(frame.viewport);
  const auto active_view = output_framerate::NativeViewport(owner);
  if ((bound && bound != owner) || (active_view && *active_view != frame.viewport)) return Match::CONFLICT;
  if (fg::native_options::ActiveApplicationTag(owner, backbuffer, frame.index) == Match::CONFLICT
      || (active_view && output_framerate::MatchNativeApplicationTag(
              owner, frame.viewport, frame.index, backbuffer, stream.standalone_source_begin_ns, SteadyNowNs())
          == Match::CONFLICT)) return Match::CONFLICT;
  const auto marker = fg::native_options::CurrentPresentFrame(
      reinterpret_cast<const void*>(output_framerate::NativeSwapchain(owner)), color);
  if (marker.conflicting || (marker.available && marker.frame != frame.index)) return Match::CONFLICT;
  return frame.confirmed && marker.available && marker.generation ? Match::EXACT : Match::NONE;
}

inline bool OrdinaryGuideFrameMatches12(const PresentGuideSet& capture, const PresentStream& stream,
                                        ID3D12Resource* color) {
  return OrdinaryGuideFrame12(capture, stream, color) == output_framerate::NativeFrameMatch::EXACT;
}

inline bool MatchesStandaloneDx12GuideRead(const PresentGuideSet& capture, const PresentStream& stream,
                                           IUnknown* queue, IUnknown* application_color, bool ordinary_nr) {
  const auto& read = capture.dx12_guide_read;
  const auto& source = stream.standalone_source;
  const auto& tail = capture.native_copy_tail;
  const bool ordered = !tail.sealed && capture.dx12_ordered_sr_output
      && capture.dx12_ordered_sr_output == stream.application_output;
  const auto application_buffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(application_color));
  const bool reader_matches = read != nullptr && read->HasCurrentFrontend()
      && read->forwarded_with_receipt.load(std::memory_order_acquire)
      && read->capture_serial == capture.serial && (ordered || capture.output == stream.application_output)
      && read->configuration == configuration_generation.load(std::memory_order_relaxed)
      && read->frontend_owner.lock() == stream.standalone_dx12_guide_frontend
      && read->frontend == stream.SrReaderIdentity() && read->frontend == source.frontend
      && (read->application_buffer == application_buffer || (read->application_buffer == 0 && (tail.sealed || ordered)))
      && application_buffer == source.application_color && read->buffer_generation == source.buffer_generation
      && read->present_queue == stream.standalone_dx12_queue
      && renodx::utils::directx::SameNativeObject(read->present_queue.Get(), queue)
      && (renodx::utils::directx::SameNativeObject(read->producer_queue.Get(), queue)
          || (ordered && read->game_waited.load(std::memory_order_acquire)));
  if (!reader_matches) return false;
  if (ordinary_nr && ordered) {
    // The SR command saved the guides before the game could reuse them.
    // Final-color lineage belongs to FG, not to this private NR read.
    if (!capture.NrSnapshots().Any() || stream.consumed_serial == capture.serial) return false;
    if (const auto route = output_framerate::FindSourceOutput(capture.sr_source);
        route && route != stream.application_output) return false;
    if (std::ranges::any_of(stream.standalone_sr_activity, [&](const auto& activity) {
          const auto& sr = activity.observation;
          return !activity.d3d11 && sr.owner == stream.application_output && sr.configuration == capture.sr_configuration
              && sr.returned_ns > capture.captured_ns && sr.returned_ns <= stream.application_time_ns;
        })) return false;
    if (!capture.ordinary_streamline_sr && !capture.ordinary_guide_frame) return true;
    Microsoft::WRL::ComPtr<ID3D12Resource> color;
    return SUCCEEDED(application_color->QueryInterface(IID_PPV_ARGS(&color)))
        && OrdinaryGuideFrame12(capture, stream, color.Get()) != output_framerate::NativeFrameMatch::CONFLICT;
  }
  if (!tail.sealed && !ordered) return true;
  Microsoft::WRL::ComPtr<ID3D12Resource> color;
  uint64_t generation = 0;
  UINT bytes = sizeof(generation);
  if (FAILED(application_color->QueryInterface(IID_PPV_ARGS(&color)))) return false;
  const auto buffer_generation = [&] {
    return SUCCEEDED(color->GetPrivateData(kAdaptiveOutputIdentityGuid, &bytes, &generation))
        && bytes == sizeof(generation) ? generation : uint64_t{};
  };
  if (ordered) {
    const auto& current = stream.temporal_source.pair.current;
    const auto route = output_framerate::FindSourceOutput(capture.sr_source);
    if ((route && route != stream.application_output) || !HasSingleStandaloneSr(capture, stream, application_buffer)) return false;
    const bool same_scene = stream.temporal_source_new && !stream.temporal_media_source.associated && !stream.temporal_game_reset
        && current.content == temporal_guides::Content::APPLICATION && temporal_guides::Known(current)
        && source.source_epoch == stream.temporal_epoch && source.source_sequence == current.source.sequence
        && current.region.x == 0 && current.region.y == 0 && current.region.width == capture.output_width
        && current.region.height == capture.output_height
        && capture.NrSnapshots().Any();
    if (!same_scene) return false;
    if (capture.HasOrderedScene(application_buffer, buffer_generation())) return true;
    if (!stream.temporal_fg_owner || !source.complete_scene || !source.application_attempt || !source.buffer_generation
        || source.buffer_generation != stream.standalone_dx12_buffer_generation
        || !capture.SingleViewSameQueueScene(application_buffer)) return false;
    const auto desc = color->GetDesc();
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
        && desc.SampleDesc.Count == 1 && desc.Width == current.region.width && desc.Height == current.region.height;
  }
  generation = buffer_generation();
  return generation != 0 && tail.destination == application_buffer && tail.buffer_generation == source.buffer_generation
      && output_framerate::MatchPresentColorOwner(capture.output, application_buffer) == tail.owner
      && generation == tail.destination_generation;
}

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dx12_guide_observation.hpp"
#endif

inline bool ReplacesOrderedDx11Source(const PresentStream& stream, const PresentGuideSet& candidate) {
  const auto& primary = stream.dx11_ordered_sr_primary;
  return candidate.dx11_ordered_sr_output && primary.generation != 0
      && (primary.handle != candidate.sr_source.handle || primary.generation != candidate.sr_source.generation);
}

inline PresentGuideSet* SelectStandaloneNativeGuides(const PresentStream& stream, IUnknown* color,
                                                   IUnknown* queue, bool d3d11, bool dlaa_source) {
  const bool ordinary = !d3d11 && !dlaa_source && !stream.temporal_fg_owner && stream.OrdinarySrReader();
  if (color == nullptr || queue == nullptr
      || (!ordinary && ((!stream.temporal_fg_owner && !dlaa_source) || !stream.standalone_source.complete_scene))) return nullptr;
  const auto resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color));
  PresentGuideSet* selected = nullptr;
  PresentGuideSet* ordered = nullptr;
  bool ordered_ambiguous = false;
  for (auto& candidate : present_guide_sets) {
    const bool ordered_candidate = d3d11 && !dlaa_source && candidate.dx11_ordered_sr_output;
    const bool ordered_dx12 = !d3d11 && !dlaa_source && !candidate.native_copy_tail.sealed
        && candidate.dx12_ordered_sr_output == stream.application_output && candidate.dx12_ordered_sr_output;
    const auto copied_scene = (!d3d11 && candidate.native_copy_tail.sealed
        ? candidate.native_copy_tail.destination : 0);
    if (candidate.serial == 0 || candidate.d3d11 != d3d11
        || candidate.sr_configuration != configuration_generation.load(std::memory_order_relaxed)
        || candidate.captured_ns <= stream.standalone_source_begin_ns || candidate.captured_ns > stream.application_time_ns
        || candidate.sr_sequence == 0
        || (!ordered_dx12 && (ordered_candidate ? candidate.dx11_ordered_sr_output : candidate.output) != stream.application_output)
        || (!ordered_candidate && !ordered_dx12 && candidate.sr_source.resource != resource && copied_scene != resource)) continue;
    if (ordinary && !ordered_dx12 && !copied_scene) {
      // The game submitted SR directly to this rotation. Its direct reader
      // takes precedence over another view evaluated offscreen in the same frame.
      if (candidate.dx12_direct_nr_guides && candidate.sr_recording && candidate.sr_recording->submitted.load()) return nullptr;
      continue;
    }
    if (!candidate.CurrentSrSource()) continue;
    if (ordered_dx12 && !ordinary && (candidate.output_width != stream.temporal_source.pair.current.region.width
        || candidate.output_height != stream.temporal_source.pair.current.region.height)) continue;
    if (d3d11) {
      if (candidate.sr_context != queue) continue;
      if (ordered_candidate) {
        if (stream.temporal_media_source.associated || stream.temporal_game_reset
            || candidate.output_width != stream.temporal_source.pair.current.region.width
            || candidate.output_height != stream.temporal_source.pair.current.region.height
            || stream.temporal_source.pair.current.region.x != 0 || stream.temporal_source.pair.current.region.y != 0
            || (!candidate.dx11_ordered_motion && !candidate.dx11_ordered_depth)) continue;
        if (ReplacesOrderedDx11Source(stream, candidate)) {
          // A live second view is ambiguous. The game can also recreate the
          // only SR feature without replacing its swapchain or handle address.
          const auto& primary = stream.dx11_ordered_sr_primary;
          const auto previous = features.find(reinterpret_cast<const NVSDK_NGX_Handle*>(primary.handle));
          if ((!primary.handle && !stream.dx11_ordered_provider.expired())
              || (previous != features.end() && previous->second.source_generation == primary.generation)) {
            ordered_ambiguous = true;
            continue;
          }
        }
        if (ordered != nullptr && (ordered->source_handle != candidate.source_handle
                                   || ordered->sr_source.generation != candidate.sr_source.generation)) {
          ordered_ambiguous = true;
          continue;
        }
        if (ordered == nullptr || candidate.sr_sequence > ordered->sr_sequence) ordered = &candidate;
        continue;
      }
    } else {
      if (stream.temporal_fg_owner && !candidate.dx12_full_sr_output) continue;
      if (candidate.dx12_guide_read_required
          && !MatchesStandaloneDx12GuideRead(candidate, stream, queue, color, ordinary)) continue;
      const auto [fence, value] = StandaloneDx12GuideSubmission(candidate);
      if (value == 0) continue;
      std::shared_lock completions(queue_completion_mutex);
      auto* native_queue = (candidate.dx12_guide_read != nullptr ? candidate.dx12_guide_read->producer_queue.Get()
                                                               : static_cast<ID3D12CommandQueue*>(queue));
      const auto producer = queue_completions.find(native_queue);
      if (producer == queue_completions.end() || fence.fence != producer->second.fence) continue;
      if (ordered_dx12) {
        // A superseded private copy is not another view. Compare only
        // current SR outputs whose readers actually reached this queue.
        if (ordered && ordered->sr_source != candidate.sr_source) ordered_ambiguous = true;
        else if (!ordered || ordered->serial < candidate.serial) ordered = &candidate;
        continue;
      }
    }
    if (selected != nullptr) return nullptr;
    selected = &candidate;
  }
  if (selected != nullptr || ordered == nullptr || ordered_ambiguous) return selected;
  if (ordinary) return ordered;
  if (d3d11 && !HasSingleStandaloneSr(*ordered, stream, resource)) return nullptr;
  const auto device = stream.application_output.device;
  const auto live = std::ranges::count_if(present_streams, [device, d3d11](const auto& item) {
    return item.second.application_output.device == device
        && (item.second.temporal_fg_owner || (!d3d11 && item.second.OrdinarySrReader()));
  });
  // The previous Present closes the interval, so an independent snapshot
  // cannot be offered to a later source. The direct proof remains preferred.
  return live == 1 ? ordered : nullptr;
}

inline bool CurrentSrActivity(const PresentStream& stream, const PresentStream::StandaloneSrActivity& activity,
                              output_framerate::OutputIdentity owner, bool d3d11, uint64_t configuration) {
  const auto& observation = activity.observation;
  return owner && observation.owner == owner && activity.d3d11 == d3d11 && observation.configuration == configuration
      && (!observation.temporal_recording12 || observation.temporal_recording12->submitted.load())
      && observation.returned_ns > stream.standalone_source_begin_ns && observation.returned_ns <= stream.application_time_ns;
}

// A handled DLSS-G decision can produce several physical callbacks on a
// worker, including when no tagged viewport or NR producer was available.
// This is a read-only colour veto. Leave both SDK and NR receipts untouched.
inline bool SdkPhysicalColorTurn(const OrdinaryPresentOwnerState& turn, IUnknown* chain) {
  if (!chain || fg::native_options::IsNativeBaseOnlySource(turn.output)
      || (native_passthrough_identity == reinterpret_cast<const void*>(turn.swapchain)
          && native_passthrough_input.phase == fg::native_options::PresentPhase::SDK_FORWARD)) return false;
  return output_framerate::NativeSdkOwnsPhysicalPresent(turn.output, turn.swapchain, turn.backbuffer)
      && StreamlineBaseIdentity(chain) == nullptr;
}

// Only a completed Scene Feed takeover or our own committed Present edit
// can plan changes to the next game raster. Native SDK input is independent.
inline void PlanSceneRaster(PresentStream& stream, reshade::api::command_queue* queue, HWND window,
                            scene_feed::SrSize size, scene_feed::render::Target target, bool game_jitter) {
  if (!scene_feed::Enabled()) return;
  using Family = scene_feed::engine::Family;
  const auto engine = stream.scene_engine.Get(stream.application_output.device, window);
  const auto active = scene_feed::engine::Applied(window);
  const auto family = active.family != Family::eNone ? active.family : engine.VerifiedFamily();
  const bool unreal = family == Family::eUnreal || family == Family::eUnreal4 || family == Family::eUnreal5;
  const bool dx12 = queue->get_device()->get_api() == reshade::api::device_api::d3d12;
  stream.scene_render.Delivered(queue, std::move(target), {
      .delivered = true, .game_jitter = game_jitter || active.jitter,
      .unreal = unreal || active.bias,
      .allow_jitter = !(unreal && dx12) && family != Family::eDunia && family != Family::eCreation
          && family != Family::eRespawn,
      .render_width = size.render_width, .render_height = size.render_height,
      .output_width = size.output_width, .output_height = size.output_height});
}

inline bool AdvanceApplicationInterval(PresentStream& stream, bool sdk_physical, int64_t now) {
  const auto previous = stream.application_time_ns;
  if (sdk_physical) {
    // Settle a new game Evaluate once. Its own source and output checks
    // still decide whether the result can be attributed to this window.
    const auto& activity = stream.present_sr_activity;
    const auto& call = activity.observation;
    if (activity.d3d11 || !call.owner || call.returned_ns <= previous || call.returned_ns > now
        || now - call.returned_ns > scene_feed::MAX_AGE_NS
        || call.configuration != configuration_generation.load(std::memory_order_relaxed)
        || call.owner != output_framerate::FindPresentColorOwnerForRoute(stream.application_output)) return false;
  }
  stream.scene_render.Begin(scene_feed::Generation());
  ++stream.application_sequence;
  stream.standalone_source_begin_ns = previous;
  stream.application_time_ns = now;
  if (previous != 0 && now > previous) {
    stream.application_interval_ms = static_cast<float>(now - previous) / 1'000'000.f;
  }
  return true;
}

inline void RetirePresentSrEdit(PresentStream& stream) {
  auto& dlaa = stream.dlaa;
  if (dlaa.output && dlaa.owner_attempt) dlaa.output->edit.Reset();
  dlaa.owner_attempt = 0;
  dlaa.accepted = dlaa.written = false;
  stream.dlaa_amd_analysis = {};
}

// The final image of an embedded upscaler can pass through game post FX
// without a backbuffer copy. Its committed display extent identifies the
// single presentation view independently of any NR or FG guide reader.
inline void BindEmbeddedSrOutput(PresentStream& stream, const temporal_guides::Frame& application) {
  auto& receipt = stream.present_sr_activity;
  const auto& write = receipt.observation;
  if (!write.temporal_output12 || receipt.MatchesOutput() || application.output != stream.application_output
      || write.returned_ns <= stream.standalone_source_begin_ns || write.returned_ns > stream.application_time_ns
      || application.region != temporal_guides::Rect{0, 0, write.size.output_width, write.size.output_height}) return;
  const auto owner = output_framerate::UniquePresentOwner(application.output.device);
  if (owner && write.owner == owner && output_framerate::ResolveRegisteredPresentOutput(owner) == application.output) {
    receipt.output_matched = true;
  }
}

inline bool HasPresentSrActivity(const PresentStream& stream, bool d3d11,
                                 IUnknown* color = nullptr, IUnknown* context11 = nullptr,
                                 const PresentGuideSet** matched = nullptr) {
  if (!stream.application_output) return false;
  const auto& activity = stream.present_sr_activity;
  const auto configuration = configuration_generation.load(std::memory_order_relaxed);
  if (activity.MatchesOutput()
      && CurrentSrActivity(stream, activity, output_framerate::FindPresentColorOwnerForRoute(stream.application_output),
                           d3d11, configuration)) return true;
  if (!d3d11 && stream.last_native12.sequence == stream.application_sequence
      && stream.last_native12.observation.returned_ns > stream.standalone_source_begin_ns
      && LastConfirmedNativeOutput12(stream, stream.application_time_ns)) return true;

  // Game SDK captures follow a successful call. Embedded inputs can also
  // be saved on a failed replacement, so use its actual commit receipt.
  const auto delivered = [&](const PresentGuideSet& capture) {
    if (capture.contract.sr_binding.source != sr::Source::TEMPORAL) return true;
    const auto& write = activity.observation;
    return write.temporal_output12 && write.temporal_output12 == capture.sr_source.resource
        && write.temporal_recording12 == capture.sr_recording
        && CurrentSrActivity(stream, activity, output_framerate::FindPresentColorOwnerForRoute(stream.application_output),
                             d3d11, configuration);
  };
  bool ordered = false;
  for (const auto& capture : present_guide_sets) {
    if (!capture.serial || !capture.sr_sequence || capture.d3d11 != d3d11 || capture.sr_configuration != configuration
        || reinterpret_cast<uintptr_t>(capture.device_identity) != stream.application_output.device
        || capture.captured_ns <= stream.standalone_source_begin_ns || capture.captured_ns > stream.application_time_ns) continue;
    if (capture.output == stream.application_output && capture.CurrentSrSource() && delivered(capture)) {
      if (matched) *matched = &capture;
      return true;
    }
    // A view can be bound between the SDK recording and this Present.
    if (!d3d11 && !capture.output && capture.sr_source.handle && capture.sr_source.resource_generation
        && capture.CurrentSrSource() && output_framerate::FindSourceOutput(capture.sr_source) == stream.application_output
        && delivered(capture))
      return true;
    ordered |= (d3d11 ? capture.dx11_ordered_sr_output : capture.dx12_ordered_sr_output) == stream.application_output;
  }
  if (!ordered || !color) return false;
  const auto* selected = SelectStandaloneNativeGuides(stream, color,
      d3d11 ? context11 : stream.standalone_dx12_queue.Get(), d3d11);
  if (!selected || !delivered(*selected)) return false;
  // An ordinary NR reader accepts private M/D from an intermediate. Its
  // textures alone do not establish which picture was presented.
  if (!d3d11 && selected->OrdinaryGuideReader() && !selected->native_copy_tail.sealed) {
    Microsoft::WRL::ComPtr<ID3D12Resource> image;
    const auto buffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color));
    if (!selected->SingleViewSameQueueScene(buffer)
        && (FAILED(color->QueryInterface(IID_PPV_ARGS(&image))) || !OrdinaryGuideFrameMatches12(*selected, stream, image.Get()))) {
      return false;
    }
  }
  if (matched) *matched = selected;
  return true;
}

// Delivery belongs to the current image. A retained TAA pass or usable
// guide texture does not by itself establish an SR write.
inline PresentSrChoice ChoosePresentSr(const PresentStream& stream, bool d3d11, bool color_access,
                                       IUnknown* color = nullptr, IUnknown* context11 = nullptr,
                                       const PresentGuideSet** matched = nullptr) {
  if ((d3d11 && stream.dx11_sr_delivered) || HasPresentSrActivity(stream, d3d11, color, context11, matched)) {
    return PresentSrChoice::GAME_SR;
  }
  if (!color_access) return PresentSrChoice::COLOR_UNAVAILABLE;
  return PresentSrChoice::DLAA;
}

// Run once before NR and other effects can change the application image.
// OBSERVE_VIEW is restricted to sampling. Every actual consumer repeats the
// source checks with CONSUME, including the current private reader receipt.
inline bool CanEstimateStandaloneFrame(const PresentStream& stream, const void* device, bool d3d11) {
  if (device == nullptr || !stream.temporal_fg_owner || !stream.standalone_source.complete_scene
      || stream.temporal_media_source.associated
      || stream.temporal_frontend != standalone_xefg_frontend.load(std::memory_order_acquire)) return false;
  const auto configuration = configuration_generation.load(std::memory_order_relaxed);
  if (!stream.standalone_sr_activity.empty()) {
    const auto owner = output_framerate::MatchNativeSwapchain(stream.temporal_frontend);
    if (owner.device == reinterpret_cast<uintptr_t>(device)
        && output_framerate::ResolveRegisteredPresentOutput(owner) == stream.application_output
        && std::ranges::any_of(stream.standalone_sr_activity, [&](const PresentStream::StandaloneSrActivity& activity) {
             return !activity.observation.original_sdk && CurrentSrActivity(stream, activity, owner, d3d11, configuration);
           })) return false;
  }
  return std::ranges::none_of(present_guide_sets, [&](const PresentGuideSet& capture) {
    // A game SR execution can be known even when its offscreen output cannot
    // be associated with S. Leave that source on the native investigation path.
    return capture.serial != 0 && !capture.provider12.sequence && !capture.dx11_ordered_sr_output
        && capture.d3d11 == d3d11 && capture.device_identity == device
        && (!capture.output || capture.output == stream.application_output)
        && capture.sr_sequence != 0 && capture.captured_ns > stream.standalone_source_begin_ns
        && capture.captured_ns <= stream.application_time_ns
        && capture.sr_configuration == configuration;
  });
}

// The camera observer has already associated a unique scene with the
// application frame. That view only selects the next watch. No previous
// depth pixels are eligible for delivery.
inline void ArmStandaloneSceneDx12(PresentStream& stream, reshade::api::command_list* immediate,
                                   const std::optional<temporal_backend::standalone_camera_source::FrameView>& view,
                                   uint64_t generation, const std::shared_ptr<scene_feed::dx12::DepthRequest>& previous,
                                   ID3D12CommandQueue* ordinary_queue, bool motion, bool depth) {
  auto* queue = ordinary_queue ? ordinary_queue : stream.standalone_dx12_queue.Get();
  const auto& owner = ordinary_queue ? stream.ordinary_depth_owner : stream.standalone_dx12_guide_frontend;
  if (!scene_feed::Enabled() || stream.scene_generation != scene_feed::Generation()
      || !stream.standalone_camera_token || !immediate || !queue || !owner) return;
  std::array<uintptr_t, 2 * DXGI_MAX_SWAP_CHAIN_BUFFERS> buffers;
  const auto count = output_framerate::CopyPresentBufferIdentities(
      stream.application_output, stream.standalone_source.application_color, buffers);
  if (!count) return;
  if (!stream.standalone_depth_hooks) {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(immediate->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&list);
    if (!list || !InstallCommandListStateHooks(list) || !InstallNativeCmdReset(list) || !InstallPresentSourceHooks(list)) return;
    stream.standalone_depth_hooks = true;
  }
  if (motion || depth) {
    temporal_backend::standalone_camera_source::observer.WatchVelocity(
        stream.standalone_camera_token, stream.standalone_camera_source, std::span(buffers).first(count), true, depth, motion);
  }
  if (!generation || !view) return;
  auto request = std::make_shared<scene_feed::dx12::DepthRequest>();
  if (request->scene_generation != stream.scene_generation || !scene_feed::Enabled()) return;
  request->queue = queue;
  request->frontend = owner;
  // Share only across adjacent watches on this physical output. Dropping the
  // watch releases idle buffers; in-flight packets retain their own resources.
  request->pool = previous && previous->frontend == request->frontend && previous->queue == request->queue
      ? previous->pool : std::make_shared<scene_feed::dx12::DepthPool>();
  request->configuration = configuration_generation.load(std::memory_order_relaxed);
  if (temporal_backend::standalone_camera_source::observer.ArmDepth(
          stream.standalone_camera_token, *view, generation, std::span(buffers).first(count), request,
          +[](ID3D12Resource* resource) -> uint64_t { return native_renderer::Texture(resource).image; }, ordinary_queue != nullptr)) {
    stream.standalone_depth_request = std::move(request);
#if defined(NR_NEXUS_DEV_CONTROL)
    scene_feed::dx12::depth_diagnostics::armed.fetch_add(1, std::memory_order_relaxed);
#endif
  }
}

inline void ApplyOrderedDx11Reset(PresentStream& stream, const PresentGuideSet* capture, temporal_backend::FrameDx12& frame) {
  if (capture && ReplacesOrderedDx11Source(stream, *capture)) {
    frame.reset = true;
    stream.standalone_dx11_early.reset_capture = capture->serial;
  }
}

inline void RememberOrderedDx11GuideSource(PresentStream& stream, const PresentGuideSet* capture,
                                          uint64_t epoch, uint64_t sequence) {
  const auto& delivery = stream.standalone_guides;
  if (capture == nullptr || !capture->dx11_ordered_sr_output || !delivery.HasGuides(epoch, sequence)) return;
  if ((capture->dx11_ordered_motion && delivery.guides.motion_ready
       && delivery.HasGameMotion())
      || (capture->dx11_ordered_depth && delivery.guides.depth_ready && delivery.native_depth
          && delivery.native_depth_source != 0 && delivery.native_depth_source == capture->native_depth_source)) {
    stream.dx11_ordered_sr_primary = capture->sr_source;
    stream.dx11_ordered_provider = capture->provider11.owner;
  }
}

// A direct SR capture can supply just motion or just depth. Complete it
// from the same scene before effects change the application color.
inline uint64_t SharedPartialDx11Capture(const PresentGuideSet* guides, reshade::api::color_space space) {
  if (guides == nullptr || guides->standalone_only || !guides->dx11_full_sr_output || guides->dx11_ordered_sr_output
      || (space != reshade::api::color_space::hdr10_pq && space != reshade::api::color_space::scrgb
          && space != reshade::api::color_space::srgb)) return 0;
  const auto fields = guides->Dx11NormalizedFields();
  return fields.motion != fields.depth ? guides->serial : 0;
}

inline const scene_feed::dx11::ue4::Fields* StandaloneSceneFieldsDx11(const PresentStream& stream) {
  const auto& fields = stream.scene_fields;
  const auto& current = stream.temporal_source.pair.current;
  if (!scene_feed::Enabled() || stream.scene_generation != scene_feed::Generation()
      || !fields || !stream.standalone_source.complete_scene || stream.temporal_media_source.associated
      || current.content != temporal_guides::Content::APPLICATION || current.output != stream.application_output
      || current.source.sequence != stream.application_sequence || current.region.x || current.region.y
      || !SceneFieldsMatchDx11(*fields, stream.application_output.generation, stream.application_sequence,
                               current.region.width, current.region.height)) return nullptr;
  return &*fields;
}

inline bool XeFGScenePhaseSupported(const scene_feed::dx11::ue4::Fields& scene) {
  return scene.jitter_known && std::abs(scene.jitter_x) <= .5f && std::abs(scene.jitter_y) <= .5f;
}

inline scene_feed::Source StandaloneMotionSource(const temporal_backend::client::Delivery& delivery) {
  if (!delivery.guides.motion_ready || !delivery.guides.motion) return scene_feed::Source::NONE;
  if (delivery.discovered_motion) return scene_feed::Source::DISCOVERED;
  return delivery.reconstructed_motion ? scene_feed::Source::RECONSTRUCTED : scene_feed::MotionSource(delivery.motion_source);
}

inline scene_feed::Source StandaloneDepthSource(const temporal_backend::client::Delivery& delivery) {
  if (!delivery.guides.depth_ready || !delivery.guides.depth) return scene_feed::Source::NONE;
  if (delivery.native_depth) {
    return delivery.discovered_depth ? scene_feed::Source::DISCOVERED : scene_feed::Source::GAME;
  }
  return delivery.depth_binding == temporal_backend::client::DepthBindingDx12::FIXED_PLANE
      ? scene_feed::Source::PLANE : scene_feed::Source::NONE;
}

inline void ObserveStandaloneGuides(PresentStream& stream) {
  using scene_feed::Source;
  const auto& output = stream.application_output;
  const auto& delivery = stream.standalone_guides;
  const auto sequence = stream.application_sequence;
  if (!output || stream.temporal_media_source.associated || !delivery.HasGuides(stream.temporal_epoch, sequence)
      || stream.temporal_source.pair.current.source.sequence != sequence) return;
  const auto motion = StandaloneMotionSource(delivery);
  const auto depth = StandaloneDepthSource(delivery);
  if (motion == Source::NONE && depth == Source::NONE) return;
  const bool pair = delivery.HasNativePair(stream.temporal_epoch, sequence) && !delivery.reset
      && !stream.temporal_game_reset && stream.temporal_source.pair.continuous;
  const bool supplied_motion = scene_feed::Native(motion) || motion == Source::RECONSTRUCTED;
  if (supplied_motion || scene_feed::Native(depth)) {
    scene_feed::Evidence evidence{.motion = supplied_motion, .depth = scene_feed::Native(depth),
                                  .jitter = pair, .exact_view = pair, .motion_source = motion, .depth_source = depth};
#if defined(NR_NEXUS_DEV_CONTROL)
    evidence.rules.decode = delivery.motion_decoder;
#endif
    scene_feed::Refine(output, output.generation, sequence, evidence);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  ++stream.present_work.guides;
#endif
  scene_feed::Record(output, output.generation, sequence, scene_feed::Consumer::GUIDES, motion, depth);
}

// The queue receipt and the two normalized fields have independent
// lifetimes. Let the late reader acquire only genuinely missing inputs.
inline PresentGuideSet::NrFields SubmittedStandaloneFields(const PresentStream& stream, uint64_t sequence,
                                                         bool include_nr, bool include_early = true) {
  PresentGuideSet::NrFields fields;
  const auto add = [&](const temporal_backend::client::Delivery& delivery) {
    if (!delivery.HasGuides(stream.temporal_epoch, sequence)) return;
    fields.motion |= delivery.SuppliedMotion() && !delivery.picture_motion;
    fields.depth |= delivery.SuppliedDepth();
  };
  if (include_early) add(stream.standalone_guides);
  if (include_nr) add(stream.temporal_delivery);
  return fields;
}

// DX11 pre-effects FG and the DLAA color writer share the same lease. A
// failed submitted read cannot be retried from an unfenced texture.
template <typename Submit>
inline bool ReadStandaloneFieldsDx11(PresentStream* stream, temporal_backend::FrameDx12* frame,
    const PresentGuideSet* capture, const scene_feed::dx11::ue4::Fields* scene,
    bool allow_scene_motion, bool force_flow, const Submit& submit, PresentGuideSet::NrFields have = {},
    temporal_backend::CompositionSourceDx12* composition = nullptr, uint32_t* composition_flags = nullptr) {
  if (bridge.context_native == nullptr) return false;
  const auto saved = capture ? capture->Dx11NormalizedFields() : PresentGuideSet::NrFields{};
  auto* motion = !have.motion && saved.motion ? capture->motion11 : nullptr;
  auto* depth = !have.depth && saved.depth ? capture->depth11 : nullptr;
  if (capture) {
    const auto& contract = capture->contract;
    frame->reset |= contract.frame_reset != 0;
    frame->native_jitter_known = contract.has_jitter && contract.input_width && contract.input_height
        && std::isfinite(contract.jitter_x) && std::isfinite(contract.jitter_y);
    if (frame->native_jitter_known) {
      frame->native_jitter_u = contract.jitter_x / contract.input_width;
      frame->native_jitter_v = contract.jitter_y / contract.input_height;
    }
  }
  if (force_flow) {
    motion = nullptr;
  }
  // History resets belong to the consuming model. The source already
  // removed invalid reprojection and tagged the current object vectors.
  if (scene) frame->reset |= scene->game_reset;
  const bool scene_motion = !have.motion && !motion && allow_scene_motion && !force_flow && scene && scene->motion;
  const bool normalized_depth = !have.depth && !depth && scene && scene->depth;
  if (composition && scene && scene->camera_known) composition->lens = {scene->view_to_clip[0], scene->view_to_clip[5]};
  if (scene_motion) {
    motion = scene->motion.Get();
  }
  if (normalized_depth) depth = scene->depth.Get();

  // The camera reader can supply a raw DSV even if the temporal pass
  // supplied only M. Borrow it through the same DX11 lease as any other D.
  namespace camera = temporal_backend::standalone_camera_source;
  const auto& view = stream->standalone_camera_frames[frame->source_sequence % stream->standalone_camera_frames.size()];
  const bool observed = !have.depth && !depth && scene_feed::Enabled() && view
      && view->frame == temporal_backend::standalone_xefg_camera::FrameId{frame->source_generation, frame->source_sequence}
      && view->surface.depth_resource;
  if (observed) depth = reinterpret_cast<ID3D11Texture2D*>(view->surface.depth_resource);
  if (!motion && !depth) return false;
  const auto observed_id = observed ? StandaloneDepthIdentity(view->surface.depth_resource) : 0;
  const bool sdk_depth = observed && capture && (!capture->dx11_ordered_sr_output || capture->dx11_ordered_depth)
      && capture->native_depth_source == observed_id;
  const bool discovered = normalized_depth || (observed && !sdk_depth);
  std::optional<bool> reversed;
  if (sdk_depth) {
    reversed = (capture->contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
  } else if (observed && stream->standalone_camera && stream->standalone_camera->frame == *view) {
    reversed = stream->standalone_camera->depth_direction == camera::DepthDirection::REVERSED;
  }
  const auto explicit_camera = StandaloneStreamlineCamera11(*stream, capture);
  if (scene_motion || (normalized_depth && !frame->native_jitter_known)) {
    frame->native_jitter_known = scene->jitter_known && std::isfinite(scene->jitter_x) && std::isfinite(scene->jitter_y);
    frame->native_jitter_u = frame->native_jitter_known ? scene->jitter_x / scene->width : 0.f;
    frame->native_jitter_v = frame->native_jitter_known ? scene->jitter_y / scene->height : 0.f;
  }
  if (observed && explicit_camera && capture->contract.input_width && capture->contract.input_height) {
    frame->native_jitter_known = true;
    frame->native_jitter_u = explicit_camera->constants->jitter_x / capture->contract.input_width;
    frame->native_jitter_v = explicit_camera->constants->jitter_y / capture->contract.input_height;
    frame->reset |= explicit_camera->constants->reset;
  } else if (observed && !frame->native_jitter_known && view->jitter_ndc) {
    frame->native_jitter_known = true;
    frame->native_jitter_u = (*view->jitter_ndc)[0] * .5f;
    frame->native_jitter_v = (*view->jitter_ndc)[1] * -.5f;
  }
  if (!stream->standalone_depth11) {
    stream->standalone_depth11 = std::make_unique<temporal_backend::StandaloneDepthDx11>(
        std::span{reinterpret_cast<const std::byte*>(__bridge_depth.data()), __bridge_depth.size()},
        &renodx::utils::directx::SameNativeObject,
        std::span{reinterpret_cast<const std::byte*>(__bridge_motion.data()), __bridge_motion.size()});
  }
  auto lease = stream->standalone_depth11->Capture(bridge.device11_base, bridge.context_native,
      bridge.device12, bridge.queue, depth, frame->source_generation, frame->source_sequence, motion,
      /*keep_motion_on_invalid_depth=*/true, scene_motion ? scene->coverage.Get() : nullptr);
  if (!lease) return false;
  auto* motion12 = lease.Motion12();
  auto* coverage12 = lease.Coverage12();
  bool submitted = false;
  const auto prior_value = stream->standalone_guides.value;
  const auto* prior_fence = stream->standalone_guides.fence.Get();
  const auto status = lease.SubmitRead([&](ID3D12Resource* depth12) {
    if (motion12 && scene_motion) {
      // Decoded fields already use current-to-previous UV over the visible image.
      frame->native_motion = motion12;
    } else if (motion12 && capture) {
      const auto& contract = capture->contract;
      const auto extent = motion12->GetDesc();
      const bool low = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
      const scene_feed::Mapping mapping{
          .view = {contract.motion_x, contract.motion_y, (low ? contract.input_width : capture->output_width),
                   (low ? contract.input_height : capture->output_height)},
          .width = static_cast<uint32_t>(extent.Width), .height = extent.Height};
      mapping.BindMotion(frame, motion12, contract.motion_scale_x, contract.motion_scale_y,
                         (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0);
    }
    if (depth12 && observed) {
      if (composition && !sdk_depth) composition->observed_depth = observed_id;
      if (composition_flags && !reversed) *composition_flags |= temporal_backend::SCENE_COMPOSE_DEPTH_DIRECTION_UNKNOWN;
      frame->native_depth = depth12;
      frame->native_depth_inverted = scene_depth::RawInverted(reversed);
      const auto extent = depth12->GetDesc();
      const auto& viewport = view->surface.viewport;
      frame->depth_view_scale_x = viewport.width / static_cast<float>(extent.Width);
      frame->depth_view_scale_y = viewport.height / static_cast<float>(extent.Height);
      frame->depth_view_offset_x = viewport.x / static_cast<float>(extent.Width);
      frame->depth_view_offset_y = viewport.y / static_cast<float>(extent.Height);
    } else if (depth12 && normalized_depth) {
      if (composition) composition->observed_depth = scene->depth_id;
      frame->native_depth = depth12;
      frame->native_depth_inverted = scene_depth::NORMALIZED_INVERTED;
    } else if (depth12 && capture) {
      const auto& contract = capture->contract;
      const auto extent = depth12->GetDesc();
      const scene_feed::Mapping mapping{
          .view = {contract.depth_x, contract.depth_y, contract.input_width, contract.input_height},
          .width = static_cast<uint32_t>(extent.Width), .height = extent.Height};
      mapping.BindDepth(frame, depth12, (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0);
    }
    auto states = Dx11SharedStates(coverage12);
    if (coverage12 && normalized_depth && depth12) states.depth_camera = SceneCoverageCameraDx11(*scene);
    submitted = submit(&states);
  });
  auto& delivery = stream->standalone_guides;
  if (FAILED(status)) {
    delivery = {};
    return true;
  }
  const auto epoch = frame->source_generation;
  const auto sequence = frame->source_sequence;
  if (!submitted || !delivery.HasGuides(epoch, sequence)
      || (delivery.value == prior_value && delivery.fence.Get() == prior_fence)) return true;
  const bool used_scene_motion = scene_motion && frame->native_motion
      && delivery.motion_source == temporal_backend::MotionSourceDx12::NATIVE;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (used_scene_motion && coverage12) {
    temporal_backend::xefg_stage_timing::TraceSparseTransfer(
        epoch, sequence, motion, scene->coverage.Get(), depth, motion12, coverage12, frame->native_depth,
        delivery.fence.Get(), delivery.value);
  }
#endif
  if (frame->native_motion) {
    delivery.reconstructed_motion = used_scene_motion && (!scene->discovered_motion || delivery.reconstructed_motion);
    delivery.discovered_motion = used_scene_motion && !delivery.reconstructed_motion;
  }
  if (frame->native_depth && delivery.native_depth) {
    delivery.discovered_depth = discovered;
    delivery.native_depth_source = observed ? observed_id
        : normalized_depth ? StandaloneDepthIdentity(reinterpret_cast<uint64_t>(depth)) : capture->native_depth_source;
    if (observed) delivery.native_depth_convention_known = reversed.has_value();
  }
  if (capture) {
    if (frame->native_motion && delivery.HasGameMotion()) {
      delivery.native_motion_source = capture->native_motion_source;
      if (delivery.discovered_depth && capture->contract.has_jitter && capture->contract.input_width
          && capture->contract.input_height) {
        delivery.StampGameMotionPhase(capture->native_motion_source, delivery.native_depth_source, epoch, sequence,
                                      {capture->contract.jitter_x, capture->contract.jitter_y});
      }
    }
    if (frame->native_motion && frame->native_depth && capture->dx11_full_sr_output
        && frame->native_jitter_known && capture->contract.has_jitter) {
      delivery.StampNativePair(capture->serial, capture->native_motion_source, capture->native_depth_source,
                               epoch, sequence, {capture->contract.jitter_x, capture->contract.jitter_y});
    }
    PublishStandaloneStreamlineCamera(*stream, explicit_camera, delivery, capture, epoch, sequence);
    RememberOrderedDx11GuideSource(*stream, capture, epoch, sequence);
  }
  ObserveStandaloneGuides(*stream);
  return true;
}

inline void SubmitPreEffectsXeFGDx11(const temporal_backend::Dx11PreEffectsSource& captured, void* raw) noexcept {
  const auto& request = *static_cast<const PreEffectsXeFGDx11Attempt*>(raw);
  GuardHook([&] {
    if (captured.queue == nullptr || captured.color == nullptr || captured.application_color == nullptr
        || captured.producer_fence == nullptr || captured.producer_value == 0
        || captured.buffer_generation == 0 || captured.application_attempt == 0) return;
    const BridgeDeviceLock depth_section;
    if (!depth_section.OwnsSection()) {
      // CapturePreEffects invokes this reader synchronously on the
      // application's immediate D3D11 Present thread.
      Microsoft::WRL::ComPtr<ID3D11Device> application_device;
      captured.application_color->GetDevice(&application_device);
      if (!application_device || !dx11_context_state::Flags(application_device.Get())) return;
    }
    RuntimeLock lock(runtime_mutex);
    const auto entry = present_streams.find(request.logical);
    if (entry == present_streams.end() || request.output != entry->second.application_output
        || captured.queue != bridge.queue) return;
    const auto application_color = reinterpret_cast<uintptr_t>(
        renodx::utils::directx::NativeIdentity(captured.application_color));
    if (application_color == 0 || request.application_color != application_color) return;
    bool share_with_nr = request.share_with_nr;
    if (share_with_nr) {
      D3D11_TEXTURE2D_DESC application_desc{};
      captured.application_color->GetDesc(&application_desc);
      const auto staged_desc = captured.color->GetDesc();
      // The Bridge's own NR inputs describe the unconverted application
      // color. A frontend snapshot that swizzled or changed it is not shared.
      share_with_nr = application_desc.Format == staged_desc.Format && application_desc.Width == staged_desc.Width
          && application_desc.Height == staged_desc.Height && application_desc.SampleDesc.Count == 1
          && staged_desc.SampleDesc.Count == 1;
    }
    auto& stream = entry->second;
    const auto& pair = stream.temporal_source.pair;
    const bool fg_guides = stream.temporal_fg_owner && EffectiveIndependentFgEnabled()
        && !WriterUsesColorOnly(stream.temporal_fg_ui)
        && stream.temporal_frontend == reinterpret_cast<uintptr_t>(captured.frontend);
    const bool scene_sr = video::SceneSrAttached(captured.frontend) && video::SceneSrActive();
    const bool video_guides = video::UsesGuides(captured.frontend) && video::Attached(captured.frontend)
        && stream.standalone_source.Matches(reinterpret_cast<uintptr_t>(captured.frontend), application_color,
            captured.buffer_generation, captured.application_attempt, request.epoch, request.sequence);
    const bool sr_layer = request.layer.converted
        && (stream.present_sr == PresentSrChoice::DLAA || (scene_sr && stream.present_sr != PresentSrChoice::GAME_SR));
    if ((!fg_guides && !video_guides && !sr_layer)
        || stream.temporal_epoch != request.epoch || pair.current.source.sequence != request.sequence
        || !stream.temporal_source_new || stream.temporal_source_pending || stream.temporal_media_source.associated
        || stream.temporal_delivery.edited) return;
    if (request.layer.converted && (fg_guides || sr_layer) && scene_feed::Enabled()) {
      GuardHook([&] {
        auto& layers = stream.discovered_layers;
        if (!layers || layers->generation != scene_feed::Generation()) return;
        if (layers->work.queue && layers->work.queue.Get() != captured.queue) {
          layers = std::make_unique<scene_layers::Stream>();
        }
        if (captured.producer_fence->GetCompletedValue() < captured.producer_value
            && FAILED(captured.queue->Wait(captured.producer_fence, captured.producer_value))) return;
        layers->images = {};
        layers->Record(captured.queue, captured.color, {}, request.epoch, request.sequence,
                       request.layer.converted, request.layer_rule);
      });
    }
    if (request.layer_only || (!fg_guides && !video_guides)) return;
    const auto& prior = stream.standalone_dx11_early;
    const bool same_capture = prior.color == captured.color && prior.producer_fence == captured.producer_fence
        && prior.producer_value == captured.producer_value && prior.buffer_generation == captured.buffer_generation
        && prior.application_attempt == captured.application_attempt && prior.color_space == captured.color_space;
    const auto have = SubmittedStandaloneFields(stream, request.sequence, fg_guides && !video_guides, same_capture);
    if (have.motion && have.depth) return;
    auto* native_guides = SelectStandaloneNativeGuides(stream, captured.application_color,
        renodx::utils::directx::NativeIdentity(bridge.context_native), true, !fg_guides);
    if (request.partial_capture != 0
        && (!share_with_nr || native_guides == nullptr || native_guides->serial != request.partial_capture)) return;
    const bool native_only = !TemporalGuideEstimationEnabled();
    const bool video_nr = video_guides && video::OwnsNr(video::SceneSrAttached(captured.frontend));
    const auto* scene = StandaloneSceneFieldsDx11(stream);
    if (native_only && !native_guides && !scene) return;
    if (native_guides != nullptr && native_guides->dx11_ordered_sr_output) share_with_nr = false;
    const bool xefg = fg_guides && standalone_xefg_frontend.load(std::memory_order_acquire) == stream.temporal_frontend;
    const bool virtual_view = !xefg || (native_guides == nullptr
        && CanEstimateStandaloneFrame(stream, renodx::utils::directx::NativeIdentity(bridge.device11_base), true));
    if (request.share_with_nr && !share_with_nr && !virtual_view) return;
    stream.standalone_dx11_early = {.output = request.output, .shared_with_nr = share_with_nr,
        .partial_capture = request.partial_capture,
        .color_space = captured.color_space, .source_epoch = request.epoch, .source_sequence = request.sequence,
        .buffer_generation = captured.buffer_generation, .application_attempt = captured.application_attempt,
        .application_color = application_color, .color = captured.color,
        .producer_fence = captured.producer_fence, .producer_value = captured.producer_value};
    const InjectedCommandScope injected;
    temporal_backend::FrameDx12 frame{.color = captured.color, .color_state = D3D12_RESOURCE_STATE_COMMON,
        .color_space = captured.color_space, .source_generation = request.epoch, .source_sequence = request.sequence,
        .reset = !pair.continuous, .visible_x = pair.current.region.x, .visible_y = pair.current.region.y,
        .visible_width = pair.current.region.width, .visible_height = pair.current.region.height};
    const bool force_flow = PreferEstimatedMotion();
    auto composition = stream.CompositionSource();
    uint32_t composition_flags = 0;
    const auto submit = [&](const temporal_backend::client::GuideSubmission::NativeStates* states = nullptr) {
      if (video_guides && !fg_guides && !native_only && !native_guides && !share_with_nr
          && sr::video::passes_before.load() == 0
          && stream.standalone_submission.TryStage(captured.queue, frame,
              {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.standalone_guides,
              captured.producer_fence, captured.producer_value, RequestedTemporalNvof(),
              RequestedAmdAnalysisSettings(), RequestedTemporalDepthPolicy())) return true;
      const bool depth_only = have.motion && !frame.native_motion;
      if (!frame.native_motion && !frame.native_depth
          && (depth_only || (same_capture && stream.standalone_guides.HasGuides(request.epoch, request.sequence)))) return false;
      if (have.depth) frame.want_estimated_depth = false;
      return stream.standalone_submission.Submit(captured.queue, frame,
          {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.standalone_guides,
          captured.producer_fence, captured.producer_value, nullptr, RequestedTemporalNvof(),
          (virtual_view ? nullptr : &kStandaloneCameraShader), nullptr, RequestedAmdAnalysisSettings(),
          &kStandaloneSdkDepthShader, nullptr, false, share_with_nr || video_guides, RequestedTemporalDepthPolicy(),
          /*snapshot_for_xefg=*/false, /*early_camera_completion=*/!virtual_view, native_only || depth_only,
          states, nullptr, false, {}, video_nr, nullptr, {}, composition, composition_flags);
    };
    ApplyOrderedDx11Reset(stream, native_guides, frame);
    // The independent SR reader consumes these same normalized fields even
    // when NR and FG are disabled.
    if (!ReadStandaloneFieldsDx11(&stream, &frame, native_guides, scene, fg_guides || video_guides,
                                  force_flow, submit, have, &composition, &composition_flags)
        && !native_only && submit()) {
      ObserveStandaloneGuides(stream);
    }
  });
}

// SDK status requires a different lock from the application stream. Read
// it only for a new receiver, binding or first submission on this output.
inline native_fg_input::GameInputProbe ProbeGameInput(reshade::api::swapchain* swapchain,
    const output_framerate::OutputIdentity& output, int64_t now) {
  native_fg_input::GameInputProbe probe{
      .binding = output_framerate::ReadGameInputBinding(reinterpret_cast<uintptr_t>(swapchain), now),
      .receiver = output,
      .xe_revision = fg::xefg::OwnershipRevision()};
  // A manual route still cannot overwrite a running game FSR stream.
  // A successful SDK yield removes this exact registration.
  if (!fg::input::route.Automatic()) {
    probe.observed.competing = probe.binding.fsr_epoch != 0;
    return probe;
  }
  // The application's registered buffers can identify this Present even
  // when the optional native chain identity could not be obtained.
  if (output && !output.view && probe.binding.output == output && !probe.binding.HasCandidate()) return probe;
  if (!probe.binding.native_output || (!output.view && probe.binding.output != output)) {
    probe.observed.competing = true;
    return probe;
  }
  {
    RuntimeLock lock(runtime_mutex);
    if (const auto it = present_streams.find(swapchain); it != present_streams.end()) {
      const auto& prior = it->second.game_input_probe;
      if (prior.binding == probe.binding && prior.receiver == output && prior.xe_revision == probe.xe_revision) return prior;
    }
  }
  probe.observed = native_fg_input::ReadAutomaticGameInput(output, now);
  return probe;
}

// Reuse the game's successful SR recording and its ordered reader on a
// regular swapchain. An application turn supplies the buffer identity here,
// never a synthetic FG frontend or a discovery result.
inline const OrdinaryPresentOwnerState* OrdinarySrTurn12(
    const PresentStream& stream, reshade::api::swapchain* swapchain, ID3D12CommandQueue* queue, ID3D12Resource* color) {
  const auto attempt = CurrentOrdinaryPresentAttempt(swapchain);
  const auto entry = ordinary_present_attempts.find(swapchain);
  if (!attempt || entry == ordinary_present_attempts.end() || entry->second.attempt != attempt) return nullptr;
  const auto& turn = entry->second;
  if (!turn.swapchain || !turn.output || !turn.event_access.allowed || turn.event_access.requires_off_turn
      || turn.event_access.context || turn.sdk_owner || turn.sdk_call || turn.off_recording
      || turn.output != stream.application_output || turn.output.view || stream.fg_multiplier != 1
      || turn.monitor_configuration != configuration_generation.load(std::memory_order_relaxed)
      || turn.queue != reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(queue))
      || turn.backbuffer != reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color))
      || output_framerate::MatchPresentColorOwner(turn.output, turn.backbuffer) != turn.output) return nullptr;
  // The intermediate handoff has a single owner. An existing FG reader
  // keeps priority, including on a different queue or device.
  if (std::ranges::any_of(present_streams, [&](const auto& entry) {
        const auto& active = entry.second.standalone_dx12_guide_frontend;
        return &entry.second != &stream && active && !active->ordinary_nr;
      })) return nullptr;
  // A frame can deliver native Streamline tags without an inner NGX
  // evaluation. Keep this output's reader available for the next SDK call.
  if (stream.real_guides) return &turn;
  // A repeated application callback may have no new SR. Keep the reader
  // available briefly, but never widen the interval used by the selector.
  const bool captured = std::ranges::any_of(present_guide_sets, [&](const PresentGuideSet& set) {
    return !set.d3d11 && set.serial && set.sr_sequence && set.sr_recording && (set.motion || set.depth)
        && set.sr_configuration == turn.monitor_configuration && set.sr_source.device == turn.output.device
        && set.sr_source.resource && set.sr_source.resource != turn.backbuffer && (!set.output || set.output == turn.output)
        && set.captured_ns <= stream.application_time_ns
        && (set.captured_ns > stream.standalone_source_begin_ns
            || (stream.OrdinarySrReader() && stream.application_time_ns - set.captured_ns <= scene_feed::MAX_AGE_NS));
  });
  const auto& original = stream.original_sr12;
  const bool warm = original.owner == turn.output && original.configuration == turn.monitor_configuration
      && original.returned_ns > stream.standalone_source_begin_ns && original.returned_ns <= stream.application_time_ns
      && stream.application_time_ns - original.returned_ns <= kPresentGuideMaxAgeNs;
  return captured || warm ? &turn : nullptr;
}

inline bool GameDepthReady12(const native_fg_input::Image& depth, uintptr_t motion, uintptr_t color,
                             ID3D12CommandQueue* queue, ID3D12Device* device, bool enqueue) {
  return depth.identity && depth.identity != motion && depth.identity != color
      && depth.width && depth.height && depth.Ready(queue, device, enqueue)
      && (depth.copy_on_read || temporal_backend::dx12::NativeDepthSrvFormat(depth.texture->GetDesc()) != DXGI_FORMAT_UNKNOWN);
}

inline ID3D12Resource* CapturedMotion12(const PresentGuideSet& set) {
  if (set.dx12_guide_read && set.dx12_ordered_sr_output && !set.native_copy_tail.sealed
      && !set.NrSnapshots().motion) return nullptr;
  return set.dx12_guide_read ? set.dx12_guide_read->motion.Get() : set.motion;
}

inline ID3D12Resource* CapturedDepth12(const PresentGuideSet& set) {
  if (set.dx12_guide_read && set.dx12_ordered_sr_output && !set.native_copy_tail.sealed
      && !set.NrSnapshots().depth) return nullptr;
  auto* depth = set.dx12_guide_read ? set.dx12_guide_read->depth.Get() : set.depth;
  return depth && temporal_backend::dx12::NativeDepthSrvFormat(depth->GetDesc()) != DXGI_FORMAT_UNKNOWN ? depth : nullptr;
}

inline bool MatchesGameTags12(const ordinary_sl_guides::Receipt& tags, const fg::input::Lease& lease,
                              std::optional<uint64_t> game_token) {
  return !game_token || lease.source != fg::input::Source::DLSS_G
      || (tags.key.viewport == lease.context && (!tags.key.frame || *tags.key.frame == *game_token));
}

inline bool HasApplicationDepth12(const PresentStream& stream, ID3D12Resource* color, ID3D12CommandQueue* queue,
                                  bool* has_motion = nullptr) {
  bool has_depth = false;
  if (has_motion) *has_motion = false;
  const auto buffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color));
  const auto lease = fg::input::route.Current();
  std::optional<uint64_t> game_token;
  if (lease && stream.temporal_fg_owner && lease.frontend == stream.temporal_frontend) {
    const auto packet = native_fg_input::batch.Peek(lease, buffer);
    if (packet.frame) {
      game_token = packet.frame->token;
      using native_fg_input::Frame;
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      if (SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device)))) {
        const auto& motion = packet.Field(&Frame::motion);
        const auto& depth = packet.Field(&Frame::depth);
        const auto& params = packet.frame->parameters;
        has_depth = GameDepthReady12(depth, motion.identity, buffer, queue, device.Get(), false);
        if (has_motion && params) {
          const auto finite = [](float x) { return std::isfinite(x) && x != sl::INVALID_FLOAT; };
          *has_motion = params->motion_compatible && finite(params->scale_x) && finite(params->scale_y)
              && params->scale_x && params->scale_y
              && (!params->jittered || (finite(params->jitter_x) && finite(params->jitter_y)))
              && motion.identity && motion.identity != depth.identity && motion.identity != buffer
              && motion.width && motion.height && motion.Ready(queue, device.Get(), false);
        }
        if (has_depth && (!has_motion || *has_motion)) return true;
      }
    }
  }
  const auto* capture = SelectStandaloneNativeGuides(stream, color, queue, false,
      !stream.temporal_fg_owner && !stream.OrdinarySrReader());
  if (!capture && !stream.temporal_fg_owner) {
    // Direct NR clones already belong to the submitted application recording.
    // They do not have a second, private FG reader.
    for (const auto& set : present_guide_sets) {
      if (!set.dx12_direct_nr_guides || set.dx12_guide_read_required || set.output != stream.application_output
          || set.sr_source.resource != buffer || set.captured_ns <= stream.standalone_source_begin_ns
          || set.captured_ns > stream.application_time_ns || (capture && set.serial <= capture->serial)
          || !set.sr_recording || !set.sr_recording->commands_closed.load() || !set.sr_recording->submitted.load()
          || set.sr_configuration != configuration_generation.load(std::memory_order_relaxed)
          || !set.CurrentSrSource() || set.sr_source.resource_generation != AdaptiveResourceGeneration(color)) continue;
      capture = &set;
    }
  }
  if (capture) {
    has_depth |= CapturedDepth12(*capture) != nullptr;
    if (has_motion && CapturedMotion12(*capture)
        && (!(capture->contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered)
            || LookJitter(capture->contract))) *has_motion = true;
  }
  if (has_depth && (!has_motion || *has_motion)) return true;
  // This probe only suppresses discovery. Reserve a DSV copy at the actual read.
  const auto tags = ordinary_sl_guides::ReadApplication(stream.application_output, queue, stream.standalone_source_begin_ns,
      stream.application_time_ns, capture ? &capture->sr_source : nullptr, has_motion && !*has_motion, !has_depth);
  if (tags && MatchesGameTags12(*tags, lease, game_token)) {
    has_depth |= tags->depth.texture != nullptr;
    if (has_motion) *has_motion |= tags->motion.texture && tags->motion_compatible;
  }
  return has_depth;
}

// This lease follows the application's queue and output. The availability of
// DLAA color access or a particular FG algorithm is unrelated to depth.
inline ID3D12CommandQueue* BeginOrdinaryDepth12(PresentStream& stream, reshade::api::swapchain* swapchain,
                                              reshade::api::command_queue* queue, ID3D12Resource* color,
                                              uint32_t width, uint32_t height) {
  const auto& current = stream.temporal_source.pair.current;
  if (!stream.temporal_source_new || stream.temporal_source_pending || stream.temporal_media_source.associated
      || current.output != stream.application_output || current.output.view || current.content != temporal_guides::Content::APPLICATION
      || current.source.kind != present_frame_policy::SourceKind::APPLICATION
      || current.source.generation != current.output.generation || current.source.sequence != stream.application_sequence
      || current.region.x || current.region.y || current.region.width != width || current.region.height != height
      || !stream.temporal_epoch || !hooks_enabled.load(std::memory_order_acquire)
      || !queue_tracking_active.load(std::memory_order_acquire)) return nullptr;
  if (stream.ordinary_depth_pause) {
    --stream.ordinary_depth_pause;
    return nullptr;
  }
  const auto attempt = CurrentOrdinaryPresentAttempt(swapchain);
  const auto entry = ordinary_present_attempts.find(swapchain);
  if (!attempt || entry == ordinary_present_attempts.end() || entry->second.attempt != attempt) return nullptr;
  const auto& owner = entry->second;
  if (!owner.pre_effects_full_color || owner.producer_conflict || owner.output != current.output || !owner.swapchain
      || owner.monitor_configuration != configuration_generation.load(std::memory_order_relaxed)) return nullptr;

  auto* direct = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
  renodx::utils::directx::NativeFromReShadeProxy(&direct);
  if (!direct || direct->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
      || owner.queue != reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(direct))
      || owner.backbuffer != reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color))
      || output_framerate::MatchPresentColorOwner(current.output, owner.backbuffer) != current.output) return nullptr;
  const auto order = standalone_camera_queue_order.load(std::memory_order_acquire);
  if (order && (!stream.ordinary_depth_owner || order->queue != direct)) return nullptr;
  if (!order && stream.ordinary_depth_owner) return nullptr;
  if (std::ranges::any_of(present_streams, [&](const auto& entry) {
        const auto& other = entry.second;
        return &other != &stream && (other.standalone_camera_token || (other.application_output
            && other.application_output.device == current.output.device
            && other.application_time_ns > stream.standalone_source_begin_ns
            && other.application_time_ns <= stream.application_time_ns));
      })) return nullptr;
  if (!stream.ordinary_depth_owner) {
    // Execute is already hooked by the host. No Signal/Wait hooks for a
    // single Direct queue and no hook installation under the runtime lock.
    const std::unique_lock lock(queue_hook_mutex, std::try_to_lock);
    if (!lock || !queue_hook_installed
        || (*reinterpret_cast<void***>(direct))[kQueueSlotExecuteCommandLists] != native_queue_execute_target) return nullptr;
    stream.ordinary_depth_owner = std::make_shared<native_guide_queue::GuideFrontend>(owner.swapchain, current.output.generation);
  } else if (stream.ordinary_depth_owner->frontend != owner.swapchain
             || stream.ordinary_depth_owner->generation != current.output.generation
             || stream.standalone_camera_source != temporal_backend::standalone_camera_source::SourceIdentity(queue)) {
    return nullptr;
  }
  if (stream.temporal_video_input.width) stream.video_source = stream.standalone_source;
  stream.standalone_source = {.frontend = owner.swapchain, .application_color = owner.backbuffer,
      .buffer_generation = current.output.generation, .application_attempt = attempt.serial,
      .source_epoch = stream.temporal_epoch, .source_sequence = current.source.sequence, .complete_scene = true};
  return direct;
}

inline void ObserveTemporalApplication(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                                       int64_t application_started_ns = 0,
                                       Dx11PreEffectsFallback* dx11_pre_effects = nullptr,
                                       bool full_dx11_pre_effects_event = false) {
  if (queue == nullptr || swapchain == nullptr || queue->get_device() != swapchain->get_device()
      || queue->get_device() == nullptr || swapchain->get_back_buffer_count() == 0) return;
  const auto api = queue->get_device()->get_api();
  if (api != reshade::api::device_api::d3d12 && api != reshade::api::device_api::d3d11) return;
  using temporal_backend::client::CompanionStatus;
  std::shared_ptr<temporal_backend::client::Module> module;
  CompanionStatus companion;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
    companion = temporal_backend::client::modules.status;
  }

  const auto color = swapchain->get_current_back_buffer();
  if (color.handle == 0) return;
  const auto output = output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain), color.handle);
  if (!output) {
    // Two proxy receivers can make the next Present ambiguous. Do not
    // allow a previously prepared independent writer to survive that loss.
    if (api == reshade::api::device_api::d3d12 && (fg::input::route.Automatic()
        || native_guide_queue::GuideFrontend::HasOrdinaryReaders()
        || standalone_camera_queue_order.load(std::memory_order_acquire))) {
      RuntimeLock lock(runtime_mutex);
      if (auto it = present_streams.find(swapchain); it != present_streams.end()) {
        it->second.RetireOrdinaryDepth12();
        if (it->second.OrdinarySrReader()) it->second.RetireDx12GuideFrontend();
        if (!fg::input::route.Automatic()) return;
        it->second.game_input_probe = {};
        it->second.temporal_fg_owner = false;
        it->second.temporal_frontend = 0;
      }
    }
    return;
  }
  auto* frontend = reinterpret_cast<IDXGISwapChain4*>(swapchain->get_native());
  const auto owns = (module == nullptr ? nullptr
      : api == reshade::api::device_api::d3d12 ? module->owns_frontend12 : module->owns_frontend11);
  const bool has_frontend = owns != nullptr && owns(frontend);
  const bool video_output = has_frontend && video::Attached(frontend);
  const bool scene_sr_frontend = video_output && api == reshade::api::device_api::d3d11 && video::SceneSrAttached(frontend);
  const bool scene_sr_active = scene_sr_frontend && video::SceneSrActive();
  temporal_backend::VideoExtent scene_sr_output{};
  if (scene_sr_frontend) {
    UINT bytes = sizeof(scene_sr_output);
    if (FAILED(frontend->GetPrivateData(temporal_backend::VIDEO_OUTPUT_EXTENT_DXGI, &bytes, &scene_sr_output))
        || bytes != sizeof(scene_sr_output)) scene_sr_output = {};
  }
  if (!video_output && api == reshade::api::device_api::d3d12 && video::CarrierSrRequested()
      && scene_feed::Enabled() && temporal_callbacks_active.load(std::memory_order_acquire) && hooks_enabled.load()) {
    video::RequestSourceScreen(0, 0, static_cast<HWND>(swapchain->get_hwnd()));
  }
  temporal_backend::HdrTargetDx12 hdr_target;
  const bool hdr_enabled = has_frontend && hdr_output::Attached(frontend, &hdr_target);
  const bool video_guides = video_output && video::UsesGuides(frontend);
  uint32_t installed_engine = UINT32_MAX;
  UINT installed_size = sizeof(installed_engine);
  if (has_frontend && (FAILED(frontend->GetPrivateData(kIndependentFrontendEngine, &installed_size, &installed_engine))
      || installed_size != sizeof(installed_engine) || installed_engine > kDlssMfgEngine)) installed_engine = UINT32_MAX;
  // A presentation transform alone does not own an FG stream.
  const bool own_window = has_frontend && (!(video_output || hdr_enabled) || installed_engine != UINT32_MAX);
  const auto installed_choice = InstalledMfgChoice(frontend, installed_engine);
  const auto retired_trial = own_window && (installed_engine == 1 || installed_engine == kNvidiaVfgEngine)
      && pending_fg_startup_algorithm.load(std::memory_order_acquire) != UINT32_MAX
      ? ReadRetiredStreamlineTrial(frontend) : std::nullopt;
  const bool vfg_window = installed_engine == kNvidiaVfgEngine || (installed_choice && installed_choice->model == 2);
  const bool frayxel_window = installed_engine == kDlssMfgEngine && installed_choice
      && installed_choice->model == ui::independent_fg_panel::kDlssMfgFrayxelModel;
  const bool color_only = vfg_window || frayxel_window;
  const bool requested = own_window ? EffectiveIndependentFgEnabled(color_only) : RequestedIndependentFgEnabled();
  const bool watch_game_input = requested && api == reshade::api::device_api::d3d12
      && (own_window || fg::input::route.Automatic()) && !bridge::IsCarrierProcess();
  temporal_dxgi::StartupReceipt startup;
  UINT startup_size = sizeof(startup);
  if (!own_window && (frontend == nullptr
      || FAILED(frontend->GetPrivateData(temporal_dxgi::INDEPENDENT_STARTUP_INFO, &startup_size, &startup))
      || startup_size != sizeof(startup))) {
    startup = {};
  }
  const bool shared_dlss_mfg = startup.outcome == temporal_dxgi::StartupOutcome::GAME_DLSS_MFG;
  temporal_backend::ApplicationFrameIdentityDxgi application_identity;
  UINT identity_size = sizeof(application_identity);
  if (!has_frontend || FAILED(frontend->GetPrivateData(temporal_backend::APPLICATION_FRAME_IDENTITY_DXGI,
          &identity_size, &application_identity)) || identity_size != sizeof(application_identity)) {
    application_identity = {};
  }
  const auto provider = (api == reshade::api::device_api::d3d12 && !has_frontend
      ? fg::xefg::ReadSourceTemporalAssociation(reinterpret_cast<uintptr_t>(swapchain), frontend)
      : fg::xefg::SourceTemporalAccess{});
  const auto provider_feed = (ExternalIndependentFgGuideFeedEnabled() && fg::xefg::SourceTemporalFeedReady(provider)
      ? provider.Identity() : fg::xefg::SourceTemporalIdentity{});
  const auto provider_application_registration = (provider_feed
      ? output_framerate::MatchPresentColorOwner(output, color.handle)
      : output_framerate::OutputIdentity{});
  const auto provider_backbuffer = (provider_feed ? reinterpret_cast<uintptr_t>(
      renodx::utils::directx::NativeIdentity(reinterpret_cast<ID3D12Resource*>(color.handle))) : 0);
  const bool provider_consumer = provider_feed && provider_application_registration;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT application_format = DXGI_FORMAT_UNKNOWN;
  if (api == reshade::api::device_api::d3d12) {
    const auto desc = reinterpret_cast<ID3D12Resource*>(color.handle)->GetDesc();
    if (desc.Width > UINT32_MAX || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return;
    width = static_cast<uint32_t>(desc.Width);
    height = desc.Height;
    application_format = desc.Format;
  } else {
    D3D11_TEXTURE2D_DESC desc{};
    reinterpret_cast<ID3D11Texture2D*>(color.handle)->GetDesc(&desc);
    width = desc.Width;
    height = desc.Height;
    application_format = desc.Format;
  }
  if (width == 0 || height == 0) return;
  const auto source_size = temporal_dxgi::ReadSourceSize(frontend, width, height);
  const auto space = swapchain->get_color_space();
  if (!hdr_enabled && (shared_dlss_mfg || (!has_frontend && hdr::Requested()))) {
    hdr_output::ObserveUnwrappedGameSource(reinterpret_cast<uintptr_t>(swapchain), output.generation,
                                           space, application_format, width, height);
  }
  const auto now = (application_started_ns != 0 ? application_started_ns : SteadyNowNs());
  const auto game_probe = watch_game_input ? ProbeGameInput(swapchain, output, now) : native_fg_input::GameInputProbe{};
  if (api == reshade::api::device_api::d3d11) {
    auto* native = reinterpret_cast<ID3D11Device*>(queue->get_device()->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&native);
    temporal_media::mf::PollBody(native);
  }
  bool capture_pre_effects = false;
  bool camera_hooks_ready = api != reshade::api::device_api::d3d12;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> dx12_guide_queue;
  const bool independent_reader = own_window && requested && (!color_only || NeedsPresentNrGroup()
      || video_guides || (!video_output && PresentSrRequested() && sr::AllowPresentDlaa()));
  const bool nr_reader = api == reshade::api::device_api::d3d12 && !has_frontend && !provider_consumer
      && NeedsPresentNrGroup()
      && (ngx_dlss_evaluate_seen.load(std::memory_order_relaxed)
          || last_original_guides12.load(std::memory_order_acquire) > now - kPresentGuideMaxAgeNs)
      && !screenshot::WantsFinalPresent()
      && !fg::xefg::InProxyPresent() && !bridge::IsCarrierProcess();
  if (api == reshade::api::device_api::d3d12 && (independent_reader || nr_reader)) {
    auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
    const bool guide_hooks_ready = InstallQueueCompletionHooks(native_queue);
    camera_hooks_ready = independent_reader && guide_hooks_ready;
    if (guide_hooks_ready && (nr_reader || application_identity.buffer_generation != 0) && TracksNativeGuideQueue(native_queue)) {
      dx12_guide_queue = native_queue;
    }
  }
  PreEffectsXeFGDx11Attempt early_xefg;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> before_ui;
  scene_feed::layer_rule::Sample layer_rule;
  bool nothing_over = false;
  {
    RuntimeLock lock(runtime_mutex);
    auto& stream = present_streams[swapchain];
    if (stream.application_output != output) {
      stream.RetireOrdinaryDepth12();
      stream.ordinary_depth_pause = 0;
      scene_feed::Forget(stream.application_output);
      stream.RetireDx12GuideFrontend();
      stream.standalone_sr_activity.clear();
      const auto& activity = stream.present_sr_activity;
      if (!activity.MatchesOutput() || activity.observation.returned_ns <= stream.application_time_ns
          || activity.observation.owner != output_framerate::FindPresentColorOwnerForRoute(output)) {
        stream.present_sr_activity = {};
      }
      stream.pending_native12 = {};
      stream.last_native12 = {};
      // Before SR may have delivered to this registered output before its first Present.
      if (stream.lite.generation != output.generation) {
        stream.lite = {};
        stream.lite_recordings.clear();
      }
      ForgetStandaloneCameraSource(stream.standalone_camera_source);
      stream.standalone_camera_source = {};
      stream.standalone_camera_token = 0;
      stream.standalone_camera_frames = {};
      stream.standalone_depth_sources = {};
      stream.standalone_camera_samples_sequence = 0;
      stream.standalone_camera_samples_epoch = 0;
      stream.dx11_ordered_sr_primary = {};
      stream.dx11_ordered_provider.reset();
      if (std::exchange(stream.temporal_fg_variable, false)) {
        output_framerate::PublishIndependentVariable(stream.application_output, 0);
      }
      stream.application_output = output;
      stream.application_sequence = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
      stream.present_work = {};
#endif
      stream.application_time_ns = 0;
      stream.application_interval_ms = 0.f;
      stream.temporal_source.Reset();
      stream.temporal_fg_status.reset();
      stream.temporal_fg_status_ns = 0;
      ++stream.temporal_fg_pacing_reset;
      stream.temporal_fg_ui = {};
      stream.temporal_fg_cadence = {};
      stream.temporal_external_input_ns = 0;
      stream.temporal_external_input_owner = {};
      stream.temporal_external_fg_motion = {};
      stream.temporal_xefg_ui.reset();
      stream.temporal_xefg_tensor_logged = false;
      stream.temporal_fg_ui.intel_device_max = stream.temporal_fg_ui.intel_receiver_max = 0;
      stream.temporal_vfg_status.reset();
      stream.temporal_ffx_pacing.reset();
      stream.temporal_fsr_output_limit.reset();
      stream.temporal_registered_frontend = 0;
      stream.temporal_registered_window = nullptr;
    }
    bool sdk_physical = false;
    if (api == reshade::api::device_api::d3d12 && !has_frontend && !provider_consumer
        && fg::native_options::ObservesPresentDecisions()) {
      const auto attempt = CurrentOrdinaryPresentAttempt(swapchain);
      const auto owner = ordinary_present_attempts.find(swapchain);
      sdk_physical = attempt && owner != ordinary_present_attempts.end() && owner->second.attempt == attempt
          && owner->second.output == output && SdkPhysicalColorTurn(owner->second, frontend);
    }
    const bool advanced = AdvanceApplicationInterval(stream, sdk_physical, now);
    if (advanced) stream.sr_layers = {};
    scene_feed::taa_dx12::PassSize taa_size;
    if (advanced && api == reshade::api::device_api::d3d12) {
      embedded_fsr2::Finish(queue->get_device(), static_cast<uintptr_t>(color.handle), [&] {
        // Finish calls this only for a temporal pass linked to this output.
        stream.scene_render.game_taa = true;
        return stream.scene_engine.Get(output.device, static_cast<HWND>(swapchain->get_hwnd())).VerifiedFamily();
      }, &taa_size);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (sdk_physical) {
      ++stream.present_work.sdk_physical;
      if (advanced) ++stream.present_work.sdk_base;
    }
#endif
    stream.dx11_sr_delivered = false;
    stream.nr_scene_view = false;
    stream.present_sr_attempt = 0;
    stream.present_sr = PresentSrChoice::OFF;
    stream.scene_fields.reset();
    stream.temporal_source_new = false;
    stream.external_source_frame = {};
    if (provider_consumer && provider_backbuffer != 0) {
      stream.external_source_frame = {.application_output = output,
          .application_registration = provider_application_registration,
          .backbuffer = provider_backbuffer, .application_sequence = stream.application_sequence,
          .sdk = provider_feed, .sdk_output = provider.output, .queue = provider.queue};
    }
    if (advanced && api == reshade::api::device_api::d3d12 && stream.pending_native12.value.observation.returned_ns) {
      ConfirmNativeOutput12(stream, reinterpret_cast<ID3D12Resource*>(color.handle));
    }
    stream.temporal_application_color_space = space;
    namespace panel = ui::independent_fg_panel;

    stream.game_input_probe = game_probe;
    const auto frontend_id = reinterpret_cast<uintptr_t>(frontend);
    if (game_probe.observed.source && !fg::input::route.AutomaticAdmitted() && RequestedIndependentFgEnabled()
        && game_probe.xe_revision == fg::xefg::OwnershipRevision()
        && game_probe.binding == output_framerate::ReadGameInputBinding(reinterpret_cast<uintptr_t>(swapchain), now)
        && output_framerate::ResolveRegisteredPresentOutput(game_probe.binding.output) == output) {
      fg::input::route.AdoptAutomatic({.source = *game_probe.observed.source, .frontend = frontend_id,
          .window = reinterpret_cast<uintptr_t>(swapchain->get_hwnd()),
          .native_output = game_probe.binding.native_output, .game_owned = true});
    }
    // The adopted protocol is fixed for this frontend. Only its current
    // output evidence can exclude the independent writer after an SDK Off.
    const bool external_native = output_framerate::NativeMode(output).value_or(0) != 0;
    const bool foreign = game_probe.observed.BlocksIndependent() || OtherFgOwnsTemporalOutput(output);
    auto& actual = stream.temporal_fg_ui;
    actual.current_output = true;
    actual.route_api = api == reshade::api::device_api::d3d12 ? panel::Runtime::Api::DX12 : panel::Runtime::Api::DX11;
    actual.scrgb = space == reshade::api::color_space::scrgb;
    const auto external_xefg = (provider.Identity()
        ? fg::xefg::ReadExternalOwner(provider.output, provider) : fg::xefg::ReadExternalOwner(output));
    const bool provider_active = external_xefg != fg::xefg::ObservedOwner::NONE;
    actual.owner = (external_xefg == fg::xefg::ObservedOwner::OPTI ? panel::Owner::OPTI_XEFG
        : provider_active ? panel::Owner::EXTERNAL_XEFG
        : shared_dlss_mfg ? panel::Owner::NEXUS_DLSS_MFG
        : foreign ? (external_native || game_probe.observed.source ? panel::Owner::GAME : panel::Owner::UNKNOWN)
        : own_window ? (installed_engine == kDlssMfgEngine ? panel::Owner::NEXUS_DLSS_MFG
            : vfg_window ? panel::Owner::NEXUS_VFG
            : installed_engine == 1 ? panel::Owner::NEXUS_XEFG
            : installed_engine == 0 ? panel::Owner::NEXUS_FSR : panel::Owner::NEXUS_UNKNOWN)
        : panel::Owner::NONE);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (api == reshade::api::device_api::d3d11 && advanced && full_dx11_pre_effects_event
        && !has_frontend && actual.owner == panel::Owner::NONE) {
      auto& timing = temporal_backend::xefg_stage_timing::ordinary11;
      if (timing.owner == swapchain && output.swapchain == reinterpret_cast<uintptr_t>(swapchain)
          && !fg::xefg::InProxyPresent() && !fg::native_options::InSdkPresent() && !bridge::IsCarrierProcess()) {
        timing.chain = frontend_id;
        timing.window = reinterpret_cast<uintptr_t>(swapchain->get_hwnd());
        timing.generation = output.generation;
        timing.sequence = stream.application_sequence;
      }
    }
#endif
    bool known_disabled_at_start = false;
    {
      std::shared_lock config(independent_fg_saved.mutex);
      known_disabled_at_start = independent_fg_saved.values.enabled.adopted == 0u;
    }
    using Startup = temporal_dxgi::StartupOutcome;
    actual.availability = panel::Availability::UNKNOWN;
    actual.attach_requires_restart = false;
    if (own_window || shared_dlss_mfg || foreign || provider_active) {
      actual.availability = panel::Availability::ATTACHED;
    } else if (startup.outcome == Startup::MISSING_COMPONENTS || companion == CompanionStatus::MISSING_OR_INCOMPATIBLE) {
      actual.availability = panel::Availability::MISSING_COMPONENTS;
    } else if (startup.outcome == Startup::FAILED || companion == CompanionStatus::LOAD_FAILED) {
      actual.availability = panel::Availability::FAILED;
    } else if (startup.outcome == Startup::UNSUPPORTED) {
      actual.availability = panel::Availability::UNSUPPORTED;
    } else if (startup.outcome == Startup::NOT_REQUESTED
               || (startup.outcome == Startup::UNKNOWN && known_disabled_at_start && companion == CompanionStatus::READY)) {
      actual.availability = panel::Availability::NOT_ATTACHED;
      actual.attach_requires_restart = true;
    }
    actual.installed_engine = (shared_dlss_mfg ? std::optional(panel::Engine::NVIDIA_DLSS_MFG)
        : installed_engine <= kDlssMfgEngine ? std::optional(static_cast<panel::Engine>(installed_engine)) : std::nullopt);
    actual.retired_streamline_trial = retired_trial;
    actual.dlss_game_streamline = shared_dlss_mfg;
    actual.dlss_game_admitted_model.reset();
    actual.dlss_game_capability.reset();
    actual.dlss = installed_choice;
    if (!own_window || !requested
        || actual.owner != panel::Owner::NEXUS_DLSS_MFG
        || stream.temporal_registered_frontend != reinterpret_cast<uintptr_t>(frontend)) actual.dlss_rate.reset();
    actual.external_input_registered = static_cast<bool>(provider_feed);
    if (!provider_consumer || stream.temporal_external_input_owner != provider_feed) {
      stream.temporal_external_input_ns = 0;
      stream.temporal_external_input_owner = {};
      stream.temporal_external_fg_motion = {};
    }
    actual.external_input_submitted = stream.temporal_external_input_ns != 0
        && now >= stream.temporal_external_input_ns && now - stream.temporal_external_input_ns < 750'000'000;
    if (!own_window) {
      actual.enabled.reset();
      if (!foreign && !requested && actual.attach_requires_restart) actual.enabled = false;
      if (shared_dlss_mfg) {
        const auto applied = fg::native_options::ReadGameMfgAppliedOptions(output);
        const auto accepted = (applied ? std::optional(applied->multiplier) : std::nullopt);
        const auto schedule = output_framerate::Read(output, now);
        const auto startup_model = dlss_mfg_startup.load(std::memory_order_acquire).model;
        const bool native_xefg = startup_model == 1;
        const bool native_frayxel = startup_model == panel::kDlssMfgFrayxelModel;
        if (applied && actual.owner == panel::Owner::NEXUS_DLSS_MFG) {
          if (native_xefg) {
            if (const auto model_capacity = native_game_xefg::AdmittedCapacity(stream)) {
              actual.ObserveNativeStreamlineCapability(1u, applied->max_generated, applied->dynamic_supported, *model_capacity);
            }
          } else if (native_frayxel) {
            if (const auto model_capacity = native_game_frayxel::AdmittedCapacity(stream)) {
              actual.ObserveNativeStreamlineCapability(panel::kDlssMfgFrayxelModel, applied->max_generated,
                  applied->dynamic_supported, *model_capacity);
            }
          } else if (startup_model == 0) {
            actual.ObserveNativeStreamlineCapability(0u, applied->max_generated, applied->dynamic_supported);
          }
        }
        actual.dlss_game_multiplier_live = !native_xefg
            || native_game_xefg::capacity.load(std::memory_order_acquire) == native_game_xefg::kLiveCapacity;
        actual.dlss_game_multiplier_accepted = accepted;
        actual.dlss_game_multiplier_refused = (applied ? applied->refused_multiplier
                                                       : fg::native_options::GameMfgRejectedMultiplier(output));
        if (applied && applied->multiplier > 1) {
          const auto& profile = StreamlineStartupProfile().mfg;
          actual.dlss_rate = temporal_backend::dlss_mfg::LiveRateStatus{
              .delivered = schedule.sdk_group_multiplier, .refused = applied->refused_multiplier,
              .dynamic = applied->dynamic, .dynamic_supported = applied->dynamic_supported.value_or(false),
              .dynamic_refused = applied->dynamic_refused, .driver_override = profile.HasOverride(),
              // An accepted SetReflexSync does not confirm bDfgControl on the game's device.
              .device_max_generated = static_cast<uint8_t>((std::min)(5u, applied->max_generated.value_or(0))),
              .dynamic_capability_known = static_cast<uint8_t>(applied->dynamic_supported.has_value()),
              .capability_mark = static_cast<uint8_t>(applied->max_generated ? 0xd6 : 0),
              .driver_maximum = applied->driver_maximum,
              .driver_target_fps = applied->driver_target_fps,
              .reflex_limit_us = applied->reflex_limit_us.value_or(0),
              .reflex_limit_refused = applied->reflex_limit_refused
                  || (!applied->reflex_limit_us && ReadStreamlineReflexLimit().value_or(0) != 0),
              .native_vrr_fps = applied->native_vrr_fps,
              .submitted = applied->submitted};
        }
        actual.enabled = (accepted ? std::optional(*accepted > 1) : std::nullopt);
        actual.generation_scheduled = accepted && *accepted > 1 && schedule.declared_multiplier >= 2;
        actual.generated_submitted = accepted && *accepted > 1 && (schedule.sdk_group_multiplier > 1
            || (!schedule.sdk_group_multiplier && actual.dlss_rate && !actual.dlss_rate->dynamic.enabled
                && !actual.dlss_rate->driver_override && schedule.source == output_framerate::Source::NATIVE_STATE
                && schedule.observed_multiplier >= 2.));
        actual.generated_displayed = false;
        actual.consumed_input = (actual.generation_scheduled || actual.generated_submitted
            ? std::optional(fg::input::Source::DLSS_G) : std::nullopt);
        if (native_xefg || native_frayxel) {
          const auto direct = (native_xefg ? native_game_xefg::RecordedMultiplier(stream,
              applied && applied->multiplier > 1 ? applied->history_epoch : 0, SteadyNowNs())
              : native_game_frayxel::RecordedMultiplier(stream,
              applied && applied->multiplier > 1 ? applied->history_epoch : 0, SteadyNowNs()));
#if defined(NR_NEXUS_DEV_CONTROL)
          static int64_t identity_next_log = 0;
          if (accepted && now >= identity_next_log) {
            identity_next_log = now + 1'000'000'000;
            std::ostringstream evidence;
            evidence << "native MFG identity: model=" << startup_model << " accepted=" << accepted.value_or(0)
                     << " sdk=" << schedule.sdk_group_multiplier << " declared=" << schedule.declared_multiplier
                     << " applied_epoch=" << (applied ? applied->history_epoch : 0)
                     << " direct=" << direct.value_or(0);
            const auto* claim = native_game_xefg::FindClaim(stream.application_output);
            evidence << " claim=" << (claim ? claim->feature : nullptr);
            if (native_xefg) {
              const auto it = native_game_xefg::sessions.find(claim ? claim->feature : nullptr);
              if (it != native_game_xefg::sessions.end()) {
                const auto& group = *it->second;
                evidence << " group_epoch=" << group.history_epoch << " output_match=" << (group.group_output == stream.application_output)
                         << " age=" << (claim && claim->completed_ns ? SteadyNowNs() - claim->completed_ns : -1)
                         << " skipped=" << group.skip_generation << " expected=" << group.expected
                         << " total=" << group.total << " recorded_groups=" << group.groups_recorded;
              }
            }
            Log(reshade::log::level::info, evidence.str());
          }
#endif
          actual.dlss.reset();
          if (direct) {
            actual.dlss = panel::DlssMfgChoice{.model = startup_model, .multiplier = *direct};
          } else {
            if (actual.dlss_rate && actual.dlss_rate->delivered > 1) actual.dlss_rate->delivered = 0;
            actual.generated_submitted = false;
            if (native_frayxel) {
              // The game's own warmup/discovery output is real, but the
              // selected external producer has no completed group yet.
              actual.generation_scheduled = false;
              actual.consumed_input.reset();
            }
          }
        } else {
          actual.dlss.reset();
          // The game's existing GetState and matching NGX Evaluate identify
          // the active count. A driver override can differ from SetOptions.
          if (actual.generated_submitted && schedule.declared_multiplier > 1
              && (schedule.sdk_group_multiplier ? schedule.sdk_group_multiplier == schedule.declared_multiplier
                  : std::abs(schedule.observed_multiplier - schedule.declared_multiplier) < 0.1)) {
            actual.dlss = panel::DlssMfgChoice{.model = 0, .multiplier = schedule.declared_multiplier};
          }
        }
      }
    }
    const auto registered_frontend = (own_window ? reinterpret_cast<uintptr_t>(frontend) : 0);
    if (registered_frontend != stream.temporal_registered_frontend || !requested || foreign) {
      if (api == reshade::api::device_api::d3d11) stream.standalone_sr_activity.clear();
      stream.temporal_fsr_output_limit.reset();
      stream.temporal_xefg_settings_revision = 0;
      if (stream.temporal_xefg_ui) stream.temporal_xefg_ui->output_limit.reset();
      if (stream.temporal_xefg_ui && stream.temporal_xefg_ui->pacing_owner != temporal_backend::PacingOwner::UNCONFIRMED) {
        stream.temporal_xefg_ui->pacing_owner = temporal_backend::PacingOwner::UNCONFIRMED;
        ++stream.temporal_fg_pacing_reset;
      }
    }
    stream.temporal_registered_frontend = registered_frontend;
    stream.temporal_registered_window = own_window ? static_cast<HWND>(swapchain->get_hwnd()) : nullptr;
    stream.temporal_fg_owner = requested && own_window && !foreign;
    if (!stream.temporal_fg_owner && std::exchange(stream.temporal_fg_variable, false)) {
      output_framerate::PublishIndependentVariable(stream.application_output, 0);
    }
    stream.temporal_provider_consumer = provider_consumer;
    stream.temporal_frontend = (stream.temporal_fg_owner ? reinterpret_cast<uintptr_t>(frontend) : 0);
    stream.temporal_video_input = video_output ? temporal_backend::VideoExtent{width, height} : temporal_backend::VideoExtent{};
    stream.scene_sr_frontend = scene_sr_frontend;
    stream.temporal_fg_layers = stream.temporal_fg_owner && !color_only
        && (stream.temporal_frontend == standalone_xefg_frontend.load(std::memory_order_acquire)
            || (installed_engine == 0 && module && module->hdr_transport_frontend));
    stream.layer_transport = {};
    stream.layer_color_changed = hdr_enabled && hdr_output::ChangesLayerColor(application_format, space, hdr_target);
    if (api == reshade::api::device_api::d3d11) {
      auto& layers = stream.discovered_layers;
      const bool layer_fg = stream.temporal_fg_layers;
      const bool layer_sr = has_frontend && ((PresentSrRequested() && sr::AllowPresentDlaa()) || scene_sr_active);
      const bool wants_layer = (layer_fg || layer_sr) && (!video_output || scene_sr_active)
          && module && module->capture_pre_effects_with_layer11 && scene_feed::Enabled();
      if (layers && (!wants_layer || layers->generation != scene_feed::Generation())) layers.reset();
      if (wants_layer) GuardHook([&] {
        if (!layers) layers = std::make_unique<scene_layers::Stream>();
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(queue->get_native());
        renodx::utils::directx::NativeFromReShadeProxy(&context);
        const InjectedCommandScope injected;
        before_ui = layers->application11.Take(context, color.handle, &nothing_over);
        layer_rule = layers->application11.rule;
      });
    }
    stream.temporal_vfg_source = {};
    if ((!vfg_window || !stream.temporal_fg_owner) && stream.temporal_vfg_status.has_value()) {
      stream.temporal_vfg_status.reset();
      stream.temporal_vfg_pacing = {};
      actual.vfg_applied_multiplier.reset();
      actual.vfg_loaded_model.reset();
      actual.vfg_loaded_inference_backend.reset();
      actual.vfg_loaded_flow_short_side.reset();
      actual.vfg_dynamic.reset();
      if (std::exchange(stream.temporal_fg_variable, false)) {
        output_framerate::PublishIndependentVariable(stream.application_output, 0);
      }
      actual.generated_submitted = false;
      ++stream.temporal_fg_pacing_reset;
    }
    if (stream.temporal_fg_owner && dx12_guide_queue && native_guide_queue::GuideFrontend::HasOrdinaryReaders()) {
      for (auto& [_, other] : present_streams) {
        if (other.OrdinarySrReader()) other.RetireDx12GuideFrontend();
      }
    }
    const auto* ordinary = nr_reader && dx12_guide_queue && advanced && !sdk_physical && !external_native
            && !foreign && !provider_active
        ? OrdinarySrTurn12(stream, swapchain, dx12_guide_queue.Get(), reinterpret_cast<ID3D12Resource*>(color.handle))
        : nullptr;
    auto& guide_frontend = stream.standalone_dx12_guide_frontend;
    const bool guide_owner = (stream.temporal_fg_owner || ordinary) && dx12_guide_queue != nullptr;
    const auto reader = ordinary ? ordinary->swapchain : stream.temporal_frontend;
    const auto generation = ordinary ? ordinary->output.generation : application_identity.buffer_generation;
    if (guide_frontend && (!guide_owner || guide_frontend->frontend != reader
        || guide_frontend->ordinary_nr != (ordinary != nullptr) || guide_frontend->generation != generation
        || stream.standalone_dx12_queue != dx12_guide_queue)) {
      stream.RetireDx12GuideFrontend();
    }
    stream.standalone_dx12_queue.Reset();
    stream.standalone_dx12_buffer_generation = 0;
    if (guide_owner) {
      stream.standalone_dx12_queue = std::move(dx12_guide_queue);
      stream.standalone_dx12_buffer_generation = generation;
      if (!guide_frontend) {
        guide_frontend = std::make_shared<native_guide_queue::GuideFrontend>(reader, generation, ordinary != nullptr, independent_reader);
      }
    }
    const bool frontend_depth_reader = stream.temporal_fg_owner && guide_frontend && !guide_frontend->ordinary_nr;
    if (frontend_depth_reader && stream.ordinary_depth_owner) stream.RetireOrdinaryDepth12();
    struct OrdinaryWatch {
      PresentStream& stream;
      bool retained = false;
      ~OrdinaryWatch() {
        if (!retained && stream.ordinary_depth_owner) stream.RetireOrdinaryDepth12();
      }
    } watch{stream};
    if (!stream.temporal_fg_owner && !stream.ordinary_depth_owner && stream.standalone_camera_token != 0) {
      ForgetStandaloneCameraSource(stream.standalone_camera_source);
      stream.standalone_camera_source = {};
      stream.standalone_camera_token = 0;
      stream.standalone_camera_frames = {};
      stream.standalone_depth_sources = {};
      stream.standalone_camera_samples_sequence = 0;
    }
    stream.temporal_delivery.edited = false;
    stream.temporal_delivery.nr_workload = 0;
    stream.temporal_delivery.nr_used_estimated_guides = false;
    stream.temporal_source_pending = false;
    stream.standalone_submission.CancelStaged();
    stream.standalone_source = {};
    stream.carrier_depth12.key = {};
    stream.carrier_depth12.motion.reset();
    stream.carrier_depth12.clip_to_previous.reset();
    stream.video_source = {};
    auto depth_request = std::move(stream.standalone_depth_request);
    stream.standalone_depth12 = {};
    stream.velocity12 = {};
    stream.candidates12 = {};
    stream.scene_camera_motion12.reset();
    stream.scene_phase12.reset();
    // A disabled watch may still own a submitted snapshot. Reap only after
    // its fence and any independent guide readers have released it.
    if (stream.standalone_depth_hooks || stream.ordinary_depth_read_pending) {
      stream.standalone_submission.ReleaseCompletedSceneDepth();
    }
    if (stream.ordinary_depth_read_pending) {
      stream.temporal_nr_submission.ReleaseCompletedSceneDepth();
      stream.ordinary_depth_read_pending = stream.temporal_nr_submission.HasSceneDepthReaders()
          || stream.standalone_submission.HasSceneDepthReaders();
    }
    const auto discovery_generation = scene_feed::Generation();
    const bool discovery_enabled = scene_feed::Enabled();
    const bool discovery_changed = stream.scene_generation != discovery_generation;
    stream.scene_generation = discovery_generation;
    if (discovery_changed) {
      stream.carrier_depth12 = {};
      stream.scene_cameras12 = {};
      stream.scene_offsets12 = {};
      stream.RetireOrdinaryDepth12();
      stream.ordinary_depth_pause = 0;
      depth_request.reset();
      if (std::exchange(stream.scene_active, false)) scene_feed::Forget(output);
      stream.scene_engine.Reset();
    }
    stream.temporal_game_reset = false;
    stream.standalone_camera.reset();
    if (sdk_physical) {
      // Keep FG routing and resource retirement above, but never admit an
      // SDK output as scene colour or as the first frame of private NR flow.
      stream.temporal_source_pending = true;
      stream.temporal_source.Reset();
      stream.temporal_media_source = {};
      if (std::exchange(stream.scene_active, false)) scene_feed::Forget(output);
      RetirePresentSrEdit(stream);
      if (advanced && stream.lite.generation) {
        stream.lite.Advance(output.generation, configuration_generation.load(), 0, LiteRenderPending(stream));
      }
      if (advanced && PresentSrRequested()) stream.present_sr = PresentSrChoice::GAME_SR;
      return;
    }
    const bool lite_present = BeginLiteTurn(stream, swapchain);
    const bool nr_present = LiteAutomatic() ? lite_present : NeedsPresentNrGroup();
    const bool ordinary_sr = !video_output && PresentSrRequested();
    const bool dlaa_consumer = ordinary_sr && sr::AllowPresentDlaa();
    const bool carrier_sr = video_output && (video::CarrierSrRequested() || scene_sr_active);
    if (ordinary_sr) {
      stream.present_sr = dlaa_consumer ? PresentSrChoice::COLOR_UNAVAILABLE : PresentSrChoice::UNSUPPORTED_RATIO;
      if (!dlaa_consumer) {
        stream.dlaa.status = {.result = native_dlaa::Result::UNSUPPORTED, .reason = "present_scale_unavailable"};
      }
    }
    // Present flow arrives too late for the game's temporal pass.
    const bool estimated_only = PreferEstimatedMotion();
    const bool temporal_pass = api == reshade::api::device_api::d3d11 && ordinary_sr && scene_feed::Enabled()
        && !estimated_only && !foreign && !external_native;
    scene_feed::Demand demand{
        .nr = nr_present || (video_output && video::OwnsNr(scene_sr_frontend)),
        .sr = temporal_pass || dlaa_consumer || carrier_sr,
        .fg = (stream.temporal_fg_owner && !color_only) || stream.temporal_provider_consumer,
        .allow_estimation = TemporalGuideEstimationEnabled(),
        .prefer_estimated_motion = estimated_only,
        .sr_at_present = carrier_sr || (dlaa_consumer && !temporal_pass)};
    const bool scene_requested = demand.Any();
    bool unity_taa12 = false;
    const auto update_engine = [&](scene_feed::engine::ScreenFrame screen, const scene_feed::engine::Result& engine) {
      screen.owner = reinterpret_cast<uintptr_t>(swapchain);
      if ((!screen.sr && !screen.vectors && !screen.scene) || !scene_feed::Enabled() || scene_feed::Generation() != discovery_generation) {
        if (std::exchange(stream.screen_owned, false)) scene_feed::engine::Release(screen.owner);
        stream.screen_unity12 = false;
        stream.scene_vertical_focal = 0.f;
        stream.scene_orthographic = false;
        return scene_feed::engine::ScreenState{};
      }
      screen.sequence = stream.application_sequence;
      screen.window = static_cast<HWND>(swapchain->get_hwnd());
      screen.engine = engine.id;
      screen.family = engine.VerifiedFamily();
      if (screen.sr) {
        const auto requested = sr::ResolveRatio(sr::GameMode::NATIVE_AA, true);
        screen.automatic = requested.Automatic();
        screen.ratio = requested.EngineRatio();
      }
      scene_feed::engine::ScreenState lens;
      stream.screen_owned = scene_feed::engine::Present(screen, &lens);
      stream.screen_unity12 = stream.screen_owned && screen.d3d12 && screen.engine == scene_feed::engine::Id::UNITY;
      stream.scene_vertical_focal = lens.vertical_focal;
      stream.scene_orthographic = lens.orthographic;
      return lens;
    };
    if (stream.screen_owned && (!discovery_enabled || (!scene_requested && !ordinary_sr) || discovery_changed)) update_engine({}, {});
    const PresentGuideSet* selected_sr = nullptr;
    const auto select_present_sr = [&](bool eligible) {
      if (!dlaa_consumer && !(ordinary_sr && stream.dx11_sr_delivered)) return;
      const auto attempt = CurrentOrdinaryPresentAttempt(swapchain);
      const auto owner = ordinary_present_attempts.find(swapchain);
      const bool full = dlaa_consumer && eligible && module && !foreign && !external_native && !stream.temporal_source_pending
          && !fg::xefg::InProxyPresent() && attempt && owner != ordinary_present_attempts.end()
          && owner->second.attempt == attempt && owner->second.output == stream.application_output
          && owner->second.AdmitsNativeDlaa() && (api != reshade::api::device_api::d3d11 || full_dx11_pre_effects_event);
      const bool dx11 = api == reshade::api::device_api::d3d11;
      auto* context = dx11 && stream.temporal_fg_owner
          ? renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(queue->get_native())) : nullptr;
      stream.present_sr = ChoosePresentSr(stream, dx11, full, reinterpret_cast<IUnknown*>(color.handle), context, &selected_sr);
      const bool selected = stream.present_sr == PresentSrChoice::DLAA;
      demand.sr_at_present = selected;
      demand.sr = temporal_pass || selected;
      if (selected) {
#if defined(NR_NEXUS_DEV_CONTROL)
        ++stream.present_work.selected;
#endif
        stream.present_sr_attempt = attempt.serial;
        return;
      }
      auto& dlaa = stream.dlaa;
      dlaa.status = {.result = native_dlaa::Result::UNSUPPORTED, .reason = "output_has_no_color_access"};
      if (stream.present_sr == PresentSrChoice::GAME_SR) dlaa.status.reason = "upstream_sr";
      RetirePresentSrEdit(stream);
    };
    const auto observe_scene = [&](const temporal_guides::Frame* application) {
      const bool eligible = application && application->content == temporal_guides::Content::APPLICATION;
      bool committed = false;
      bool game_taa = false;
      scene_feed::SrSize rejected_input;
      bool continuous = false;
      if (api == reshade::api::device_api::d3d11) {
        bool capture = false;
#if defined(NR_NEXUS_DEV_CONTROL)
        capture = scene_capture_active.load(std::memory_order_acquire);
#endif
        const bool full = eligible && full_dx11_pre_effects_event && !fg::xefg::InProxyPresent();
        const bool interested = discovery_enabled && full && (demand.nr || demand.fg || temporal_pass || dlaa_consumer || scene_sr_active)
            && hooks_enabled.load(std::memory_order_acquire) && Dx11NativeRoute() && D3D11OnlySession();
        bool discover = false;
        bool discover_depth = false;
        bool discover_motion = false;
        bool discover_camera = false;
        scene_feed::dx11::UnityRequest unity;
        auto motion_family = scene_feed::engine::Family::eNone;
        const bool observe = interested || stream.scene_observing || capture;
        if (observe || (discovery_enabled && full && scene_feed::dx11::discovery::window.active.load(std::memory_order_acquire))) {
          auto* context = reinterpret_cast<ID3D11DeviceContext*>(queue->get_native());
          renodx::utils::directx::NativeFromReShadeProxy(&context);
          const bool peer = sr::scene_dx11::PeerPresent(context, output, stream.standalone_source_begin_ns, interested);
          if (peer) {
            if (stream.screen_owned) update_engine({}, {});
            stream.scene_observing = false;
          } else if (discovery_changed && stream.scene_observing) {
            stream.scene_engine.Reset();
            sr::scene_dx11::Reset();
            scene_feed::dx11::Reset(context, queue);
            stream.scene_observing = false;
          }
          if (interested && !peer) {
            auto* context_identity = renodx::utils::directx::NativeIdentity(context);
            const auto buffer_identity = reinterpret_cast<uintptr_t>(
                renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(color.handle)));
            auto* displayed = reinterpret_cast<IUnknown*>(color.handle);
            const bool upstream = (temporal_pass || dlaa_consumer || scene_sr_active)
                && HasPresentSrActivity(stream, true, displayed, context_identity);
            const bool scene_at_output = scene_sr_active && scene_sr_output.width == application->region.width
                && scene_sr_output.height == application->region.height;
            // URP and any other game-owned low-resolution pass can already
            // write a full-size application image. A reduced application
            // buffer instead leaves the final larger write to its frontend.
            const bool takeover = (temporal_pass || scene_at_output) && !upstream;
            const bool frontend_takeover = scene_sr_active && !upstream;
            // NR reads the latest private copies on this immediate context.
            // A standalone reader can use a different, ordered SDK view.
            bool draw_delivered = false, camera_observed = false;
            uint32_t scene_width = 0, scene_height = 0;
            bool need_motion = takeover || frontend_takeover;
            bool need_depth = takeover || frontend_takeover;
            const auto complete = [&](PresentGuideSet::NrFields supplied) {
              discover_camera |= demand.WantsGameMotion() && !supplied.motion;
              need_motion |= discover_camera;
              need_depth |= !supplied.depth;
            };
            if (demand.nr) {
              const PresentGuideSet* saved = nullptr;
              for (const auto& candidate : present_guide_sets) {
                if (!candidate.d3d11 || !candidate.serial || candidate.standalone_only
                    || (saved && saved->serial >= candidate.serial)
                    || candidate.captured_ns <= stream.standalone_source_begin_ns || candidate.captured_ns > now
                    || reinterpret_cast<uintptr_t>(candidate.device_identity) != output.device
                    || !PresentAspectMatches(candidate.output_width, candidate.output_height,
                                             application->region.width, application->region.height)
                    || ConflictingNrCapture11(stream, candidate, context_identity, output, buffer_identity)) continue;
                saved = &candidate;
              }
              complete(saved ? saved->Dx11Fields() : PresentGuideSet::NrFields{});
            }
            if (demand.fg || video_guides || (dlaa_consumer && !upstream)) {
              const auto* saved = SelectStandaloneNativeGuides(stream, displayed, context_identity, true, !demand.fg);
              complete(saved && saved->dx11_full_sr_output ? saved->Dx11NormalizedFields() : PresentGuideSet::NrFields{});
            }
            discover_depth = need_depth;
            discover_motion = need_motion;
            discover_camera &= discover_depth;
            if (stream.scene_observing) {
              const auto proof = scene_feed::dx11::FinishGraph(context, stream.application_sequence, output.generation,
                  application->region.width, application->region.height, reinterpret_cast<ID3D11Texture2D*>(color.handle));
              if (!before_ui && stream.discovered_layers) {
                before_ui = proof.before_ui;
                layer_rule = scene_layers::dx11::CameraLayer(before_ui.Get(), proof.layer_layout);
              }
              scene_width = proof.scene_width;
              scene_height = proof.scene_height;
              stream.scene_render.game_taa = proof.confirmed;
              const auto display = sr::scene_dx11::QualifyDisplay(
                  context, stream.application_sequence, output.generation, output, proof);
              stream.dx11_sr_delivered = sr::scene_dx11::TemporalActivity(
                  context, stream.application_sequence, output.generation, output);
              auto fields = display == sr::scene_dx11::DisplayStatus::READY
                  ? sr::scene_dx11::Read(context, stream.application_sequence, output.generation, &committed, &continuous)
                  : std::nullopt;
              if (need_motion && display != sr::scene_dx11::DisplayStatus::UNRELATED
                  && sr::scene_dx11::CompleteUnity(context, proof, fields)) continuous = true;
              if (display != sr::scene_dx11::DisplayStatus::UNRELATED) {
                continuous |= sr::scene_dx11::CompleteLive(context, reinterpret_cast<ID3D11Texture2D*>(color.handle),
                                                           proof, fields, need_motion, discover_depth);
              }
              if (discover_depth && display != sr::scene_dx11::DisplayStatus::UNRELATED) {
                bool reconstructed = false;
                sr::scene_dx11::CompleteDepth(context, proof, fields, nullptr, false, false,
                                               discover_camera ? &reconstructed : nullptr);
                continuous |= reconstructed;
              }
              const bool competing_sr = display == sr::scene_dx11::DisplayStatus::READY && temporal_pass
                  && dlaa_consumer && !upstream && !stream.dx11_sr_delivered && !committed;
              while (display != sr::scene_dx11::DisplayStatus::UNRELATED) {
                const auto receipt = sr::scene_dx11::Poll(context, output.generation,
                    competing_sr ? stream.application_sequence : 0, output);
                if (!receipt) break;
                if (!receipt->valid || receipt->display_rejected) continue;
                // The current base is registered below, unlike completed past frames.
                if (receipt->sequence == stream.application_sequence) {
                  committed = receipt->committed;
                  game_taa = !receipt->committed;
                  continue;
                }
                if (receipt->committed) {
                  scene_feed::Record(output, receipt->epoch, receipt->sequence, scene_feed::Consumer::SR,
                                     scene_feed::Source::RECONSTRUCTED, scene_feed::Source::DISCOVERED,
                                     {receipt->render_width, receipt->render_height, receipt->output_width, receipt->output_height});
                } else {
                  scene_feed::Record(output, receipt->epoch, receipt->sequence, scene_feed::Consumer::GAME_TAA,
                                     scene_feed::Source::NONE, scene_feed::Source::NONE);
                }
              }
              draw_delivered = proof.scale_pass && committed;
              camera_observed = proof.camera_event && fields && fields->pass_index == proof.camera_event;
              stream.dx11_sr_delivered |= committed;
              if (fields && scene_feed::Enabled() && discovery_generation == scene_feed::Generation()
                  && SceneFieldsMatchDx11(*fields, output.generation, stream.application_sequence,
                                          application->region.width, application->region.height)) {
                stream.temporal_game_reset |= fields->game_reset;
                if (temporal_pass && !proof.camera_event && fields->color_size_rejected && !committed && !upstream) {
                  game_taa = true;
                  rejected_input = {fields->width, fields->height, application->region.width, application->region.height};
                }
                stream.nr_scene_view = continuous && !committed && !game_taa && !upstream
                    && demand.nr && !demand.fg && !foreign && !external_native && !stream.temporal_source_pending;
#if defined(NR_NEXUS_DEV_CONTROL)
                proof.Attach(*fields);
#endif
                stream.scene_fields = std::move(fields);
              }
            }
            const bool inspect = need_motion || need_depth;
            const auto engine = inspect
                ? stream.scene_engine.Get(output.device, static_cast<HWND>(swapchain->get_hwnd()))
                : scene_feed::engine::Result{};
            const auto& fields = stream.scene_fields;
            const bool pass_size = fields && (fields->shader_generation || camera_observed);
            const bool independent_scene = scene_sr_frontend && scene_sr_output.width && scene_sr_output.height;
            const auto prior = independent_scene ? scene_feed::Read(output) : scene_feed::Snapshot{};
            const auto video_sr = independent_scene ? sr::video::SnapshotPresentSr() : sr::video::Observation{};
            const bool frontend_preparing = independent_scene && video_sr.preparing_sr
                && video_sr.input_width == application->region.width && video_sr.input_height == application->region.height
                && video_sr.output_width == scene_sr_output.width && video_sr.output_height == scene_sr_output.height;
            const bool frontend_delivered = independent_scene && prior.Recent(scene_feed::Consumer::SR, now)
                && prior.sr_size.render_width == application->region.width && prior.sr_size.render_height == application->region.height
                && prior.sr_size.output_width == scene_sr_output.width && prior.sr_size.output_height == scene_sr_output.height;
            if (scene_sr_frontend && (upstream || committed)) {
              stream.present_sr = PresentSrChoice::GAME_SR;
              demand.sr_at_present = false;
            }
            const auto applied = update_engine({
                .width = independent_scene ? application->region.width : pass_size ? fields->width : 0,
                .height = independent_scene ? application->region.height : pass_size ? fields->height : 0,
                .output_width = independent_scene ? scene_sr_output.width : application->region.width,
                .output_height = independent_scene ? scene_sr_output.height : application->region.height,
                .vectors = inspect && need_motion,
                // UE4's requested engine size is independent of whether
                // this base supplied a replacement (loading screens included).
                .sr = (independent_scene && frontend_takeover)
                    || (takeover && (engine.id == scene_feed::engine::Id::UNREAL || !stream.dx11_sr_delivered || committed)),
                .delivered = committed || frontend_delivered, .preparing_sr = frontend_preparing,
                .independent = independent_scene, .native_frontend = independent_scene,
                .scale_draw = takeover, .draw_delivered = draw_delivered,
                .scene_width = fields && fields->depth ? fields->width : scene_width,
                .scene_height = fields && fields->depth ? fields->height : scene_height,
                .scene = inspect ? &scene_feed::dx11::UnityScene : nullptr
            }, engine);
            sr::scene_dx11::OnPresent(context, stream.application_sequence, output.generation, inspect, takeover,
                                      sr::DispatchDx11, sr::RetireDx11, output, now, upstream,
                                      OtherFgOwnsTemporalOutput, engine, need_motion, applied.preparing);
            if (inspect && stream.screen_owned && engine.id == scene_feed::engine::Id::UNITY) {
              if (takeover && applied.draw_width && applied.draw_height) {
                unity = {reinterpret_cast<uintptr_t>(swapchain), need_motion, false,
                         applied.draw_width, applied.draw_height, applied.urp};
                discover_camera = discover_depth;
              } else if (applied.scene) {
                unity = {.owner = reinterpret_cast<uintptr_t>(swapchain), .motion = need_motion,
                         .layer = !!stream.discovered_layers, .scene_sr = takeover};
                if (takeover) discover_camera = discover_depth;
              }
            }
            stream.scene_observing = inspect;
            // A standalone depth winner has no verified temporal permutation.
            discover = inspect && (!stream.scene_fields || stream.scene_fields->layout || !stream.scene_fields->shader_generation);
            if (discover) motion_family = engine.VerifiedFamily();
            // A verified temporal pass supplies its own fields. Independent
            // depth has no shader generation and still needs the next pose.
            if (stream.scene_fields && stream.scene_fields->shader_generation) discover_camera = false;
          } else if (stream.scene_observing) {
            if (eligible && stream.screen_owned) update_engine({}, {});
            sr::scene_dx11::Reset();
            stream.scene_engine.Reset();
            stream.scene_observing = false;
          }
          if (observe && !peer && full && discovery_enabled && discovery_generation == scene_feed::Generation()) {
            scene_feed::dx11::OnPresent(context, stream.application_sequence, application->region.width,
                                        application->region.height, stream.scene_observing, output.generation,
                                        reinterpret_cast<ID3D11Texture2D*>(color.handle), discover, motion_family, discover_depth,
                                        discover_camera ? output.device : 0, queue, unity, discover_motion);
          } else if (observe && !peer) {
            scene_feed::dx11::Reset(context, queue);
          }
        }
      }
      if (ordinary && eligible && demand.nr && stream.temporal_source_new && !stream.temporal_source_pending
          && !stream.temporal_media_source.associated && application->output == ordinary->output
          && application->source.kind == present_frame_policy::SourceKind::APPLICATION
          && application->source.generation == generation && application->source.sequence == stream.application_sequence) {
        stream.standalone_source = {.frontend = reader, .application_color = ordinary->backbuffer,
            .buffer_generation = generation, .application_attempt = ordinary->attempt.serial,
            .source_epoch = stream.temporal_epoch, .source_sequence = stream.application_sequence, .complete_scene = true};
      }
      stream.scene_render.game_taa |= game_taa;
      if (eligible) BindEmbeddedSrOutput(stream, *application);
      select_present_sr(eligible);
      const auto& embedded = stream.present_sr_activity;
      const bool embedded_write = eligible && discovery_enabled && embedded.observation.temporal_output12
          && CurrentSrActivity(stream, embedded, output_framerate::FindPresentColorOwnerForRoute(output),
                               false, configuration_generation.load(std::memory_order_relaxed))
          && (embedded.MatchesOutput() || (selected_sr && selected_sr->contract.sr_binding.source == sr::Source::TEMPORAL));
      if (embedded_write) {
        demand.sr = true;
        demand.sr_at_present = false;
      }
      if (eligible && !video_output && api == reshade::api::device_api::d3d12) {
        const bool taken = embedded_write && embedded.observation.scene_taa;
        const bool at_scene = ::scene_feed::live_policy::TaaAtSceneSize(taa_size.width, taa_size.height,
            taa_size.output_width, taa_size.output_height, application->region.width, application->region.height);
        if (taken || at_scene || (stream.screen_owned && !stream.screen_unity12)) {
          const bool available = discovery_enabled && ordinary_sr && !foreign && !external_native
              && (taken || stream.present_sr != PresentSrChoice::GAME_SR);
          const auto size = taken && !at_scene ? embedded.observation.size
              : scene_feed::SrSize{taa_size.width, taa_size.height, taa_size.output_width, taa_size.output_height};
          const auto engine = available
              ? stream.scene_engine.Get(output.device, static_cast<HWND>(swapchain->get_hwnd()))
              : scene_feed::engine::Result{};
          const bool unreal = engine.id == scene_feed::engine::Id::UNREAL;
          unity_taa12 = taken && engine.id == scene_feed::engine::Id::UNITY;
          if (taken || unreal || stream.screen_owned) {
            update_engine({.width = size.render_width, .height = size.render_height,
                           .output_width = application->region.width, .output_height = application->region.height,
                           .sr = available, .delivered = taken && !(unreal && at_scene), .d3d12 = true,
                           .taa_at_scene_size = unreal && at_scene, .scene_depth = taa_size.depth}, engine);
          }
        }
      }
      if (!application || (!scene_requested && !embedded_write)) {
        if (std::exchange(stream.scene_active, false)) scene_feed::Forget(output);
        return;
      }
      scene_feed::Evidence evidence;
      if (const auto& fields = stream.scene_fields) {
        evidence = {.motion = fields->motion != nullptr, .depth = fields->depth != nullptr, .jitter = fields->jitter_known,
                    .exact_view = continuous, .motion_source = fields->discovered_motion
                        ? scene_feed::Source::DISCOVERED : scene_feed::Source::RECONSTRUCTED,
                    .depth_source = scene_feed::Source::DISCOVERED};
#if defined(NR_NEXUS_DEV_CONTROL)
        evidence.rules = fields->rules;
#endif
      }
      if (embedded_write) {
        evidence = {.motion = true, .depth = true, .jitter = true, .exact_view = true,
                    .motion_source = scene_feed::Source::DISCOVERED, .depth_source = scene_feed::Source::DISCOVERED};
      }
      scene_feed::Observe(*application, output.generation, scene_feed::Resolve(*application, demand, evidence), now);
      stream.scene_active = true;
      if (embedded_write) {
        // Embedded FSR2 already selects material mips, just like SDK SR.
        if (embedded.observation.scene_taa) {
          PlanSceneRaster(stream, queue, static_cast<HWND>(swapchain->get_hwnd()), embedded.observation.size, {}, true);
        }
        scene_feed::Record(output, output.generation, stream.application_sequence, scene_feed::Consumer::SR,
                           evidence.motion_source, evidence.depth_source, embedded.observation.size);
      } else if (committed && stream.scene_fields) {
        const scene_feed::SrSize size{stream.scene_fields->width, stream.scene_fields->height,
                                      application->region.width, application->region.height};
        PlanSceneRaster(stream, queue, static_cast<HWND>(swapchain->get_hwnd()), size, {}, true);
        scene_feed::Record(output, output.generation, stream.application_sequence, scene_feed::Consumer::SR,
                           evidence.motion_source, evidence.depth_source, size);
      } else if (game_taa) {
        scene_feed::Record(output, output.generation, stream.application_sequence, scene_feed::Consumer::GAME_TAA,
                           scene_feed::Source::NONE, scene_feed::Source::NONE, rejected_input);
      }
    };
    if (!source_size) {
      observe_scene(nullptr);
      stream.temporal_source.Reset();
      return;
    }
    const temporal_guides::Frame application{.output = output,
                                             .source = {.kind = present_frame_policy::SourceKind::APPLICATION,
                                                        .source = output.swapchain,
                                                        .generation = output.generation,
                                                        .sequence = stream.application_sequence,
                                                        .output_epoch = output.generation},
                                             .time = {.ticks = now},
                                             .region = {.width = source_size->width, .height = source_size->height},
                                             .encoding = (space == reshade::api::color_space::hdr10_pq ? temporal_guides::Encoding::PQ
                                                          : space == reshade::api::color_space::scrgb  ? temporal_guides::Encoding::SCRGB
                                                                                                       : temporal_guides::Encoding::SDR)};
    const temporal_media::Resource media_resource{color.handle, 0};
    if (module == nullptr) {
      // Independent SR and ordinary NR can consume data without the
      // estimation companion. Never borrow its last source identity.
      const bool media = scene_requested && temporal_media::registry.Inspect(media_resource).has_value();
      stream.temporal_source_pending = media;
      stream.temporal_media_source = {};
      if (scene_requested && !media) {
        stream.temporal_source_new = stream.temporal_source.Observe(application) == temporal_guides::Observation::NEW_FRAME;
        if (stream.temporal_source_new && !stream.temporal_source.pair.continuous) ++stream.temporal_epoch;
      } else {
        stream.temporal_source.Reset();
      }
      observe_scene(media ? nullptr : &application);
      return;
    }
    auto& body_delivery = stream.temporal_body_delivery;
    if (body_delivery.guides.body_readback != nullptr && body_delivery.fence != nullptr) {
      const auto completed = body_delivery.fence->GetCompletedValue();
      if (completed == UINT64_MAX) {
        body_delivery.guides = {};
      } else if (completed >= body_delivery.value) {
        const auto source = body_delivery.guides.media_body;
        temporal_media::BodyEvidence evidence{
            .valid_mask = UINT64_MAX, .observed_ns = source.observed_ns, .sample = source.sample};
        const D3D12_RANGE read{0, sizeof(evidence.luminance)};
        const D3D12_RANGE unchanged{0, 0};
        void* values = nullptr;
        auto* readback = body_delivery.guides.body_readback;
        if (SUCCEEDED(readback->Map(0, &read, &values))) {
          std::copy_n(static_cast<const float*>(values), evidence.luminance.size(), evidence.luminance.begin());
          readback->Unmap(0, &unchanged);
          temporal_media::registry.ObserveBody({source.resource, 0}, evidence);
        }
        body_delivery.guides = {};
      }
    }
    if (!dlaa_consumer && stream.dlaa.output != nullptr) stream.dlaa.Retire();
    if (!stream.temporal_fg_owner && !stream.temporal_provider_consumer && !dlaa_consumer && !video_guides) {
      stream.standalone_submission.RetireCompleted(&stream.standalone_guides);
    }
    if (!stream.temporal_fg_owner && !stream.temporal_provider_consumer && !nr_present && !dlaa_consumer && !video_guides) {
      observe_scene(temporal_pass && temporal_media::registry.Inspect(media_resource) ? nullptr : &application);
      stream.temporal_source.Reset();
      stream.temporal_source_new = false;
      stream.temporal.reset();
      stream.temporal_delivery = {};
      stream.temporal_body_submission.RetireCompleted(&stream.temporal_body_delivery);
      return;
    }
    stream.temporal_media_due = {};
    stream.temporal_media_source = temporal_media::registry.Resolve(media_resource, application);
    if ((vfg_window || (frayxel_window && fg::input::route.ForFrontend(frontend_id) == fg::input::Source::NEXUS))
        && stream.temporal_fg_owner) {
      stream.temporal_vfg_source = {
          .frontend = reinterpret_cast<uintptr_t>(frontend),
          .application_color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
              reinterpret_cast<IUnknown*>(color.handle))),
          .buffer_generation = application_identity.buffer_generation,
          .application_attempt = application_identity.application_attempt,
          .source_epoch = application_identity.buffer_generation,
          .source_sequence = stream.application_sequence};
    }
    if (!stream.temporal_media_source.associated) {
      if (const auto media = temporal_media::registry.Inspect(media_resource);
          media && !media->metadata.public_pts && !media->body_evidence) {
        stream.temporal_source_new = false;
        stream.temporal_source_pending = true;
        observe_scene(nullptr);
        ForgetStandaloneCameraSource(stream.standalone_camera_source);
        stream.standalone_camera_source = {};
        stream.standalone_camera_token = 0;
        stream.standalone_camera_frames = {};
        stream.standalone_depth_sources = {};
        if (TemporalGuideEstimationEnabled() && api == reshade::api::device_api::d3d12
            && (demand.fg || dlaa_consumer || nr_present)
            && body_delivery.guides.body_readback == nullptr) {
          auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
          renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
          const auto color_space = (space == reshade::api::color_space::hdr10_pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                    : space == reshade::api::color_space::scrgb  ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
          const InjectedCommandScope injected;
          // This backbuffer got the identified media body in native queue
          // order. Sample before NR and effects; do not advance flow while
          // the body fingerprint is in flight.
          stream.temporal_body_submission.Submit(native_queue, {.color = reinterpret_cast<ID3D12Resource*>(color.handle), .color_space = color_space, .visible_x = media->visible.x, .visible_y = media->visible.y, .visible_width = media->visible.width, .visible_height = media->visible.height, .media_body = {.resource = color.handle, .sample = media->metadata.sample, .observed_ns = now}},
                                                 {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &body_delivery);
        }
        return;
      }
    }
    if (stream.temporal_media_source.associated) {
      LARGE_INTEGER counter{}, frequency{};
      if (QueryPerformanceCounter(&counter) && QueryPerformanceFrequency(&frequency)) {
        stream.temporal_media_due = stream.temporal_media_timing.Map(
            stream.temporal_media_source, counter.QuadPart, frequency.QuadPart);
      }
    } else {
      stream.temporal_media_timing = {};
    }
    const auto observed = stream.temporal_source.Observe(stream.temporal_media_source.frame);
    stream.temporal_source_new = observed == temporal_guides::Observation::NEW_FRAME;
    if (stream.temporal_source_new && !stream.temporal_source.pair.continuous) {
      ++stream.temporal_epoch;
      stream.dx11_ordered_sr_primary = {};
      stream.dx11_ordered_provider.reset();
    }
    const auto sequence = stream.temporal_source.pair.current.source.sequence;
    const auto set_source = [&] {
      if (!stream.temporal_source_new || stream.temporal_media_source.associated) return;
      const auto owner = ordinary_present_attempts.find(swapchain);
      const bool complete = (api == reshade::api::device_api::d3d11
          ? full_dx11_pre_effects_event
          : owner != ordinary_present_attempts.end() && owner->second.pre_effects_full_color);
      stream.standalone_source = {
          .frontend = reinterpret_cast<uintptr_t>(frontend),
          .application_color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
              reinterpret_cast<IUnknown*>(color.handle))),
          .buffer_generation = application_identity.buffer_generation,
          .application_attempt = application_identity.application_attempt,
          .source_epoch = stream.temporal_epoch, .source_sequence = sequence, .complete_scene = complete};
    };
    // A guided FG reader can identify an intermediate before the SR choice.
    const bool fg_source = stream.temporal_fg_owner && !vfg_window;
    if (fg_source) set_source();
    observe_scene(stream.temporal_source_new ? &stream.temporal_source.pair.current : nullptr);
    if (!fg_source && (stream.present_sr == PresentSrChoice::DLAA || video_guides || frontend_depth_reader)) set_source();
    namespace camera_source = temporal_backend::standalone_camera_source;
    const auto camera_queue = camera_source::SourceIdentity(queue);
    ID3D12CommandQueue* ordinary_queue = nullptr;
    const bool carrier_source = api == reshade::api::device_api::d3d12 && bridge::IsCarrierProcess();
    bool discover_motion12 = false;
    bool discover_depth12 = api == reshade::api::device_api::d3d12 && discovery_enabled
        && stream.temporal_source_new
        && !stream.temporal_source_pending && !stream.temporal_media_source.associated
        && (demand.nr || demand.fg || demand.sr_at_present || video_guides);
    if (discover_depth12) {
      auto* direct = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
      renodx::utils::directx::NativeFromReShadeProxy(&direct);
      auto* image = reinterpret_cast<ID3D12Resource*>(color.handle);
      bool have_motion = false;
      const bool wants_motion = discovery_enabled && (demand.WantsGameMotion() || (video_guides && !PreferEstimatedMotion()));
      const bool missing_depth = direct && !HasApplicationDepth12(stream, image, direct,
          wants_motion ? &have_motion : nullptr);
      discover_motion12 = direct && !carrier_source && wants_motion && !have_motion;
      discover_depth12 = missing_depth;
      if (direct && carrier_source) {
        // The game DSV lives in the source process. Its depth travels with
        // this exact application color, including when no SR frontend exists.
        const auto source = bridge::ReadSourceIdentity();
        auto* device = reinterpret_cast<ID3D12Device*>(queue->get_device()->get_native());
        const bool want_camera = wants_motion && !have_motion;
        if (source && stream.carrier_depth12.Request(*source, frontend, image, direct, device, width, height,
                                                    want_camera ? &stream.temporal_source.pair : nullptr, missing_depth)) {
          set_source();
        }
        discover_depth12 = false;
      }
    }
    // A successful Unity TAA replacement above already requested the
    // camera's vectors. Its own delivered M must not withdraw that request.
    if (!carrier_source && !unity_taa12 && (discover_motion12 || stream.screen_unity12)) {
      const auto engine = discover_motion12
          ? stream.scene_engine.Get(output.device, static_cast<HWND>(swapchain->get_hwnd()))
          : scene_feed::engine::Result{};
      if (engine.id == scene_feed::engine::Id::UNITY || stream.screen_unity12) {
        update_engine({.output_width = width, .output_height = height, .vectors = discover_motion12, .d3d12 = true}, engine);
      }
    }
    if ((discover_depth12 || discover_motion12) && !frontend_depth_reader) {
      ordinary_queue = BeginOrdinaryDepth12(stream, swapchain, queue, reinterpret_cast<ID3D12Resource*>(color.handle), width, height);
#if defined(NR_NEXUS_DEV_CONTROL)
      ++stream.present_work.depth.attempts;
      if (ordinary_queue) ++stream.present_work.depth.admitted;
#endif
    }
    // Carrier receives the game's camera on the source slot, never from
    // draw calls made by its own presentation window.
    const bool camera_reader = discovery_enabled && !carrier_source && stream.temporal_fg_owner && !color_only
        && (installed_engine == 1 || installed_engine == kDlssMfgEngine)
        && stream.temporal_source_new && !stream.temporal_media_source.associated;
    if (ordinary_queue || ((discover_depth12 || discover_motion12) && frontend_depth_reader) || camera_reader) {
      std::shared_ptr<StandaloneCameraQueueOrder> camera_order;
      std::unique_lock<std::mutex> camera_submission;
      std::unique_lock<std::shared_mutex> camera_registration;
      bool camera_queue_ready = true;
      if (api == reshade::api::device_api::d3d12) {
        auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
        renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
        camera_queue_ready = ordinary_queue || camera_hooks_ready;
        if (camera_queue_ready) {
          camera_order = standalone_camera_queue_order.load(std::memory_order_acquire);
          if (!ordinary_queue && camera_order && !stream.standalone_camera_token) {
            // An entering XeFG/DLSS owner takes precedence on any queue.
            for (auto& entry : present_streams) {
              if (entry.second.ordinary_depth_owner) entry.second.RetireOrdinaryDepth12();
            }
            camera_order = standalone_camera_queue_order.load(std::memory_order_acquire);
          }
          if (camera_order == nullptr || camera_order->queue != native_queue) {
            auto& pending = PendingQueueExecute::ForQueue(native_queue);
            camera_registration = std::unique_lock(pending.mutex);
            auto* execute = pending.first;
            while (execute != nullptr && execute->queue != native_queue) execute = execute->next;
            camera_queue_ready = execute == nullptr;
            if (camera_queue_ready) {
              camera_order = std::make_shared<StandaloneCameraQueueOrder>(native_queue);
              standalone_camera_queue_order.store(camera_order, std::memory_order_release);
            }
          }
        }
        if (camera_queue_ready) {
          camera_submission = std::unique_lock(camera_order->submit_mutex, std::try_to_lock);
          if (camera_submission.owns_lock()) {
            auto* immediate = queue->get_immediate_command_list();
            auto* native = immediate == nullptr ? nullptr : reinterpret_cast<ID3D12GraphicsCommandList*>(immediate->get_native());
            renodx::utils::directx::NativeFromReShadeProxy(&native);
            camera_order->host_immediate_commands = native;
          }
        }
        if (!camera_submission.owns_lock()) {
          ForgetStandaloneCameraSource(camera_queue);
          stream.standalone_camera_token = 0;
          stream.standalone_camera_frames = {};
          stream.standalone_camera.reset();
        }
      }
      if (stream.standalone_camera_source != camera_queue) {
        ForgetStandaloneCameraSource(stream.standalone_camera_source);
        stream.standalone_camera_frames = {};
        stream.standalone_camera_token = 0;
        stream.standalone_camera_source = camera_queue;
      }
      const auto& region = stream.temporal_source.pair.current.region;
      const bool camera_turn = camera_queue_ready
          && (api != reshade::api::device_api::d3d12 || camera_submission.owns_lock());
      const auto observed_views = camera_source::observer.ObservedViews(camera_queue, stream.standalone_camera_token);
      bool native_jitter_known = false;
      uintptr_t native_depth_source = 0;
      uint64_t watched_generation = 0;
      if (camera_turn && stream.standalone_camera_token != 0 && stream.standalone_source.complete_scene) {
        auto* native_guides = SelectStandaloneNativeGuides(stream, reinterpret_cast<IUnknown*>(color.handle),
            renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(queue->get_native())),
            api == reshade::api::device_api::d3d11);
        std::optional<std::array<float, 2>> jitter;
        if (native_guides != nullptr && native_guides->contract.has_jitter
            && native_guides->contract.input_width != 0 && native_guides->contract.input_height != 0) {
          jitter = std::array{2.f * native_guides->contract.jitter_x / native_guides->contract.input_width,
                             -2.f * native_guides->contract.jitter_y / native_guides->contract.input_height};
        }
        native_jitter_known = jitter && std::ranges::all_of(*jitter, [](float value) { return std::isfinite(value); });
        if (native_guides && (api == reshade::api::device_api::d3d12 ? CapturedDepth12(*native_guides) != nullptr
                : native_guides->Dx11Fields().depth)) {
          native_depth_source = native_guides->native_depth_source;
        }
        camera_source::FrameTarget target{.source = camera_queue, .frame = {stream.temporal_epoch, sequence},
             .viewport = {static_cast<float>(region.x), static_cast<float>(region.y),
                          static_cast<float>(region.width), static_cast<float>(region.height), 0.f, 1.f},
             .jitter_ndc = jitter};
        // Native D may cover only the render grid. Motion can be output-sized.
        const auto color_viewport = target.viewport;
        bool matching_native_view = true;
        if (native_guides != nullptr && native_depth_source != 0) {
          const auto& contract = native_guides->contract;
          target.viewport = {static_cast<float>(contract.depth_x), static_cast<float>(contract.depth_y),
                             static_cast<float>(contract.input_width), static_cast<float>(contract.input_height), 0.f, 1.f};
          const camera_source::Surface* surface = nullptr;
          for (const auto& candidate : observed_views) {
            if (candidate.viewport != target.viewport
                || StandaloneDepthIdentity(candidate.depth_resource) != native_depth_source) continue;
            if (surface != nullptr && *surface != candidate) { surface = nullptr; break; }
            surface = &candidate;
          }
          if (surface != nullptr) {
            target.depth_resource = surface->depth_resource;
            target.depth_view = surface->depth_view;
          } else {
            // A different DSV with the same dimensions cannot inherit this
            // SR call's jitter or native-depth convention.
            matching_native_view = false;
          }
        }
        // No matched DSV is required for the independent MRT selector.
        if (!matching_native_view && (discover_motion12 || discover_depth12)) {
          target.viewport = color_viewport;
          target.jitter_ndc.reset();
        }
        auto view = matching_native_view || discover_motion12 || discover_depth12
            ? camera_source::observer.SealFrame(stream.standalone_camera_token, target,
                                                discover_motion12 ? &stream.velocity12 : nullptr, &color_viewport,
                                                discover_motion12 || discover_depth12 ? &stream.candidates12 : nullptr)
            : std::optional<camera_source::FrameView>{};
        if (!matching_native_view) view.reset();
        if (stream.velocity12.owner) {
          stream.velocity_family12 = stream.scene_engine.Get(output.device, static_cast<HWND>(swapchain->get_hwnd())).VerifiedFamily();
        }
        stream.standalone_camera_frames[sequence % stream.standalone_camera_frames.size()] = view;
        if (view) stream.standalone_camera = camera_source::observer.FreezeSnapshot(*view);
        if (discover_depth12 && discovery_generation == scene_feed::Generation() && view
            && stream.temporal_source.pair.current.content == temporal_guides::Content::APPLICATION) {
          auto* depth = reinterpret_cast<ID3D12Resource*>(view->surface.depth_resource);
          if (depth && depth == view->surface.depth_owner.get()) {
            watched_generation = AdaptiveResourceGeneration(depth);
            if (depth_request && watched_generation && stream.temporal_source.pair.continuous) {
              auto* displayed = reinterpret_cast<ID3D12Resource*>(color.handle);
              renodx::utils::directx::NativeFromReShadeProxy(&displayed);
              stream.standalone_depth12 = depth_request->Confirm(*view, watched_generation, displayed,
                  stream.standalone_source, configuration_generation.load(std::memory_order_relaxed));
              if (stream.standalone_depth12) {
                if (discover_motion12) {
                  temporal_backend::SceneMotionDx12 camera;
                  auto& depth12 = stream.standalone_depth12;
                  if (!bridge::SceneProjection{depth12.world_to_clip} || depth12.optics.turn_only) {
                    embedded_fsr2::ReadSceneCamera(queue->get_device(), depth12, stream.scene_camera_place12);
                  }
                  const bridge::SceneProjection projection{depth12.world_to_clip};
                  const auto previous = stream.temporal_source.pair.previous.source.sequence;
                  // PickCameraLocked: separate a moving camera offset from a
                  // static lens shift. Missing phase never rejects M or D.
                  if (stream.scene_cameras12.sequence != previous || !projection) stream.scene_offsets12 = {};
                  if (projection && camera_source::ProjectionJitter(stream.scene_offsets12, depth12.optics.phase, depth12.jitter)) {
                    stream.scene_phase12 = std::array{depth12.jitter[0] / depth12.source.width,
                                                     depth12.jitter[1] / depth12.source.height};
                  }
                  depth12.lens = {depth12.optics.x, depth12.optics.y};
                  if (stream.scene_cameras12.AdvanceRaw(projection, sequence, previous, camera.camera,
                                                        depth12.optics.turn_only, depth12.lens.turn)) {
                    stream.scene_camera_motion12 = camera;
                  }
                  depth12.lens.turn_known = stream.scene_cameras12.turn_known;
                }
                scene_feed::Refine(output, output.generation, sequence,
                    {.depth = true, .depth_source = scene_feed::Source::DISCOVERED});
              }
            }
          }
        }
        // A complete submission can have multiple scene-sized DSVs and
        // therefore no unique camera. Use the picker's live image without
        // inheriting a pose from another target or minting a copy receipt.
        auto& fields = stream.candidates12;
        auto& picked = fields.primary_depth;
        auto& picked_depth = stream.standalone_depth12;
        if (picked_depth && picked.token && picked_depth.source.surface.MatchesDepthSurface(picked.surface)) {
          picked_depth.source.field_key = picked.field_key;
        } else if (!picked_depth && discover_depth12 && discovery_generation == scene_feed::Generation()
                   && stream.temporal_source.pair.continuous && picked.token && camera_source::observer.CurrentBorrow(picked)
                   && stream.temporal_source.pair.current.content == temporal_guides::Content::APPLICATION) {
          auto* displayed = reinterpret_cast<ID3D12Resource*>(color.handle);
          renodx::utils::directx::NativeFromReShadeProxy(&displayed);
          auto* selected = static_cast<ID3D12Resource*>(picked.surface.depth_owner.get());
          picked.generation = AdaptiveResourceGeneration(selected);
          const auto& frontend_owner = ordinary_queue ? stream.ordinary_depth_owner : stream.standalone_dx12_guide_frontend;
          auto* direct = ordinary_queue ? ordinary_queue : stream.standalone_dx12_queue.Get();
          const auto configuration = configuration_generation.load(std::memory_order_relaxed);
          scene_feed::dx12::FrameDepth available{.source = picked, .frame = stream.standalone_source,
              .borrowed = frontend_owner, .configuration_id = configuration, .scene_generation = discovery_generation};
          if (picked.generation && frontend_owner && direct
              && available.Resolve(direct, displayed, configuration, stream.standalone_source)) {
            picked_depth = std::move(available);
            scene_feed::Refine(output, output.generation, sequence,
                {.depth = true, .depth_source = scene_feed::Source::DISCOVERED});
          }
        }
        picked = {};
        if (!picked_depth || !picked_depth.source.field_key) fields.depth = {};
      }
      // Use the DX11 discovery retry cadence. A confirmed snapshot
      // that no consumer actually read must not keep the watch running.
      if (ordinary_queue && stream.standalone_camera_token) {
        if (std::exchange(stream.ordinary_depth_delivered, false) || stream.velocity12.owner) {
          stream.ordinary_depth_misses = 0;
        } else if (++stream.ordinary_depth_misses >= 8) {
          stream.ordinary_depth_pause = 55;
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool host_flush = ordinary_queue && camera_turn && camera_order->host_flush_seen;
      const uint32_t dxgi_calls = ordinary_queue && camera_turn ? camera_order->dxgi_calls : 0;
      const auto turn_end = ordinary_queue && camera_turn ? camera_order->turn_end : camera_source::SubmitSite{};
#endif
      if (camera_turn && (!ordinary_queue || !stream.ordinary_depth_pause)) {
        bool observe_matrices = camera_reader;
        const void* device11_identity = nullptr;
        if (api == reshade::api::device_api::d3d11) {
          device11_identity = renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(camera_queue.device));
          if (CanEstimateStandaloneFrame(stream, device11_identity, true)) {
            // Keep depth identity and buffer versions available if a native
            // source appears before the next Present. A live feature can need
            // CPU matrices on its next draw even when this frame used estimates.
            observe_matrices = std::ranges::any_of(create_contracts, [device11_identity](const auto& entry) {
              const auto& contract = entry.second;
              return contract.source_device11_identity.Get() == device11_identity
                     && contract.source_type_confirmed && contract.source_generation != 0;
            });
          }
        }
        stream.standalone_camera_token = camera_source::observer.Activate(
            camera_queue, observe_matrices, reinterpret_cast<uintptr_t>(device11_identity));
        if (api == reshade::api::device_api::d3d12) {
          camera_order->ordinary_present_thread = ordinary_queue && stream.standalone_camera_token ? GetCurrentThreadId() : 0;
          camera_order->host_flush_seen = false;
#if defined(NR_NEXUS_DEV_CONTROL)
          camera_order->dxgi_calls = 0;
          camera_order->watch_thread = camera_order->ordinary_present_thread;
          camera_order->submit = {};
          camera_order->turn_end = {};
#endif
          auto* immediate = queue->get_immediate_command_list();
          camera_source::RegisterPrivateImmediateList(queue, immediate);
          const auto& watched = stream.standalone_camera_frames[sequence % stream.standalone_camera_frames.size()];
          if (discover_motion12 || discover_depth12) {
            GuardHook([&] {
              ArmStandaloneSceneDx12(stream, immediate, watched, watched_generation, depth_request, ordinary_queue,
                                      discover_motion12, discover_depth12);
            });
          }
        }
      }
      watch.retained = ordinary_queue && camera_turn && stream.standalone_camera_token && !stream.ordinary_depth_pause;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (ordinary_queue) {
        auto& audit = stream.present_work.depth;
        if (stream.standalone_depth12) ++audit.confirmed;
        if (camera_turn && depth_request) {
          auto armed = camera_source::observer.Diagnostics(camera_queue).armed;
          if (armed.frame.epoch == stream.temporal_epoch && armed.frame.sequence == sequence) {
            depth_request->ReadDiagnostics(armed, static_cast<bool>(stream.standalone_depth12),
                                           static_cast<bool>(stream.standalone_depth12.borrowed));
            audit.last_armed = armed;
          }
        }
        if (watch.retained) {
          ++audit.active;
          if (stream.standalone_depth_request) {
            ++audit.armed;
          } else {
            const auto info = camera_source::observer.Diagnostics(camera_queue);
            // A new interval can start before its first seal. Never report the
            // previous output's camera diagnostics as this frame's rejection.
            if (info.frame.epoch == stream.temporal_epoch && info.frame.sequence == sequence) {
              audit.last_unarmed_sequence = sequence;
              audit.last_unarmed_epoch = stream.temporal_epoch;
              audit.surfaces = info.summary_surfaces;
              audit.matched = info.matching_views;
              audit.native_lists = info.native_lists;
              audit.native_lists.turn_end = turn_end;
              audit.list_budget = info.replayed_list_budget_hits;
              audit.surface_budget = info.summary_budget_hits;
              audit.host_flush = host_flush;
              audit.dxgi_calls = dxgi_calls;
              audit.status = static_cast<uint8_t>(info.status);
              audit.selected = watched_generation != 0;
              audit.hooks = stream.standalone_depth_hooks;
            }
          }
        }
      }
#endif
      if (!ordinary_queue && sequence % 120 == 1) {
        const auto status = camera_source::observer.Diagnostics(camera_queue);
        const auto events = camera_source::ReadDx11CpuEventCounts();
        std::ostringstream message;
        message << "Independent XeFG CPU camera source: epoch=" << stream.temporal_epoch << " sequence=" << sequence
                << " status=" << static_cast<unsigned>(status.status) << " legal_updates=" << status.legal_updates
                << " mapped_invalidations=" << status.mapped_invalidations << " views=" << status.matching_views
                << " bound_draw_states=" << status.bound_draw_states << " validated=" << status.validated
                << " observed_views=" << observed_views.size();
        for (size_t index = 0; index < std::min<size_t>(observed_views.size(), 4); ++index) {
          message << " viewport" << index << '=' << observed_views[index].viewport.width << 'x' << observed_views[index].viewport.height
                  << " depth_resource" << index << '=' << observed_views[index].depth_resource
                  << " depth_identity" << index << '=' << StandaloneDepthIdentity(observed_views[index].depth_resource)
                  << " depth_view" << index << '=' << observed_views[index].depth_view;
        }
        message << " native_jitter_known=" << native_jitter_known << " native_depth_source=" << native_depth_source;
        message << " d11_initial_total=" << events.initial_data << " d11_update_total=" << events.immediate_updates_seen
                << " d11_deferred_update_total=" << events.deferred_updates_recorded << " d11_map_total=" << events.write_maps_seen;
        message << " status_epoch=" << status.frame.epoch << " status_sequence=" << status.frame.sequence
                << " draw_high_water=" << status.draw_state_high_water << " draw_budget_hits=" << status.draw_budget_hits
                << " d11_unproven_secondary=" << status.d11_unproven_secondary_executes
                << " replayed_list_budget_hits=" << status.replayed_list_budget_hits
                << " summary_surfaces=" << status.summary_surfaces << " summary_candidates=" << status.summary_candidates
                << " summary_budget_hits=" << status.summary_budget_hits << " deferred_candidates=" << status.deferred_candidates;
        const auto& provenance = status.provenance;
        message << " bindings_unproven=" << provenance.bindings_unproven
                << " first_unproven_draw=" << provenance.first_unproven_draw
                << " cpu_bound_ranges=" << provenance.bound_ranges << " cpu_byte_ranges=" << provenance.cpu_byte_ranges
                << " cpu_never_legal_ranges=" << provenance.never_legal_ranges
                << " cpu_map_invalidated_ranges=" << provenance.map_invalidated_ranges
                << " cpu_overwritten_ranges=" << provenance.overwritten_ranges << " cpu_unknown_ranges=" << provenance.unknown_ranges
                << " matrix_scan_windows=" << provenance.scanned_windows << " matrix_known64_windows=" << provenance.known64_windows
                << " matrix_finite_windows=" << provenance.finite_windows << " matrix_discovery_draws=" << provenance.discovery_draws
                << " matrix_max_v_fields=" << provenance.max_active_v_fields << " matrix_max_p_fields=" << provenance.max_active_p_fields
                << " matrix_v_only_draws=" << provenance.view_only_draws << " matrix_p_only_draws=" << provenance.projection_only_draws
                << " matrix_vp_draws=" << provenance.view_projection_draws;
        Log(reshade::log::level::info, message.str());
      }
    } else if (stream.standalone_camera_token != 0) {
      ForgetStandaloneCameraSource(stream.standalone_camera_source);
      stream.standalone_camera_source = {};
      stream.standalone_camera_token = 0;
      stream.standalone_camera_frames = {};
    }
    const bool fg_guides = stream.temporal_fg_owner && !color_only;
    capture_pre_effects = (fg_guides || video_guides) && stream.temporal_source_new
                          && api == reshade::api::device_api::d3d11
                          && !stream.temporal_delivery.HasSuppliedGuides(stream.temporal_epoch, sequence);
    if (capture_pre_effects && full_dx11_pre_effects_event && !stream.temporal_source_pending
        && !stream.temporal_media_source.associated && stream.present_sr != PresentSrChoice::DLAA
        && !stream.standalone_guides.HasSuppliedGuides(stream.temporal_epoch, sequence)) {
      const auto* device = renodx::utils::directx::NativeIdentity(
          reinterpret_cast<IUnknown*>(queue->get_device()->get_native()));
      const bool nr_reader_ready = nr_present && !video_guides && dx11_pre_effects && bridge.queue
          && bridge_state.load(std::memory_order_acquire) == BridgeState::kUp;
      const auto application_color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
          reinterpret_cast<IUnknown*>(color.handle)));
      const bool xefg = fg_guides && stream.temporal_frontend == standalone_xefg_frontend.load(std::memory_order_acquire);
      const auto* native_guides = (nr_present && bridge.context_native != nullptr
          ? SelectStandaloneNativeGuides(stream, reinterpret_cast<IUnknown*>(color.handle),
               renodx::utils::directx::NativeIdentity(bridge.context_native), true, !fg_guides) : nullptr);
      const bool video_reader = video_guides && (fg_guides || demand.allow_estimation
          || stream.scene_fields || (native_guides && (native_guides->motion11 || native_guides->depth11)));
      const auto partial_capture = nr_reader_ready && fg_guides ? SharedPartialDx11Capture(native_guides, space) : 0;
      const bool ordered_native = native_guides != nullptr && native_guides->dx11_ordered_sr_output;
      const bool share_with_nr = nr_reader_ready && (partial_capture != 0
          || (!native_guides && (demand.allow_estimation || stream.scene_fields)));
      if (application_color != 0
          && (!nr_present || video_reader || share_with_nr || ordered_native
              || (fg_guides && (stream.scene_fields || PreferEstimatedMotion()))
              || (xefg && CanEstimateStandaloneFrame(stream, device, true)))) {
        early_xefg = {.logical = swapchain, .output = output, .application_color = application_color,
                      .epoch = stream.temporal_epoch, .sequence = sequence, .share_with_nr = share_with_nr,
                      .partial_capture = partial_capture};
      }
    }
    if (video_guides && !fg_guides) capture_pre_effects = early_xefg.logical != nullptr;
    if (capture_pre_effects && dx11_pre_effects != nullptr && nr_present && !video_guides) {
      *dx11_pre_effects = {.module = module, .frontend = frontend,
                           .generation = stream.temporal_epoch, .sequence = sequence};
      capture_pre_effects = early_xefg.logical != nullptr;
    }
    // A valid layer can still need this capture after an earlier producer
    // has supplied every motion/depth field. Never rerun that producer.
    const bool layer_frame = full_dx11_pre_effects_event && stream.temporal_source_new && !stream.temporal_source_pending
        && !stream.temporal_media_source.associated && (fg_guides || stream.present_sr == PresentSrChoice::DLAA
            || (scene_sr_active && stream.present_sr != PresentSrChoice::GAME_SR));
    if (layer_frame && !before_ui && nothing_over && stream.discovered_layers) {
      stream.discovered_layers->Quiet(stream.temporal_epoch, sequence);
    }
    if (before_ui && layer_frame) {
      if (!early_xefg.logical) {
        early_xefg = {.logical = swapchain, .output = output, .application_color = StandaloneDepthIdentity(color.handle),
                      .epoch = stream.temporal_epoch, .sequence = sequence, .layer_only = true};
      }
      early_xefg.layer.source = before_ui.Get();
      early_xefg.layer_rule = layer_rule;
      capture_pre_effects = true;
    }
  }
  if (capture_pre_effects) {
    std::shared_lock module_lock(temporal_backend::client::modules.mutex);
    const auto module = temporal_backend::client::modules.current;
    module_lock.unlock();
    if (module != nullptr && module->capture_pre_effects11 != nullptr) {
      const InjectedCommandScope injected;
      if (early_xefg.layer.source && module->capture_pre_effects_with_layer11) {
        module->capture_pre_effects_with_layer11(frontend, &SubmitPreEffectsXeFGDx11, &early_xefg, &early_xefg.layer);
      } else if (early_xefg.logical != nullptr && module->capture_pre_effects_with_reader11 != nullptr) {
        module->capture_pre_effects_with_reader11(frontend, &SubmitPreEffectsXeFGDx11, &early_xefg);
      } else {
        module->capture_pre_effects11(frontend);
      }
    }
  }
}

inline void OnHostGuiOverlay(reshade::api::effect_runtime* runtime) {
  if (runtime == nullptr || !temporal_callbacks_active.load(std::memory_order_acquire)
      || shutting_down.load(std::memory_order_acquire) || independent_fg_enabled.load(std::memory_order_relaxed) == 0
      || runtime->get_device() == nullptr) return;
  auto* frontend = reinterpret_cast<IDXGISwapChain4*>(runtime->get_native());
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
  }
  if (module == nullptr) return;
  const auto api = runtime->get_device()->get_api();
  if (api == reshade::api::device_api::d3d12) {
    if (module->owns_frontend12 == nullptr || !module->owns_frontend12(frontend)
        || module->observe_host_gui12 == nullptr || module->publish_host_gui12 == nullptr || !fg::PinRuntimeCallback()) return;
    uint32_t engine = UINT32_MAX;
    UINT size = sizeof(engine);
    if (FAILED(frontend->GetPrivateData(kIndependentFrontendEngine, &size, &engine))
        || size != sizeof(engine) || !IndependentFgEnabledForEngine(engine)) return;
    DXGI_SWAP_CHAIN_DESC1 description{};
    if (SUCCEEDED(frontend->GetDesc1(&description))
        && (description.Format == DXGI_FORMAT_R10G10B10A2_UNORM || description.Format == DXGI_FORMAT_R8G8B8A8_UNORM
            || description.Format == DXGI_FORMAT_B8G8R8A8_UNORM)) {
      auto* queue = runtime->get_command_queue();
      auto* list = (queue != nullptr ? queue->get_immediate_command_list() : nullptr);
      if (list != nullptr) {
        auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
        renodx::utils::directx::NativeFromReShadeProxy(&native);
        ObserveStandaloneHostCommands(queue, list);
        GuardHook([&] { InstallCommandListStateHooks(native); });
      }
    }
    host_gui_dx12::Overlay(runtime,
        {.observe = +[](const host_gui_dx12::Draw& draw, void* context) noexcept -> uint64_t {
           auto* owner = static_cast<temporal_backend::client::Module*>(context);
           const temporal_backend::HostGuiDrawDx12 source{.frontend = draw.frontend, .queue = draw.queue,
               .complete_base = draw.complete_base, .buffer_index = draw.buffer_index};
           return owner->observe_host_gui12(&source);
         },
         .publish = +[](uint64_t observation, const host_gui_dx12::Frame& frame, void* context) noexcept {
           auto* owner = static_cast<temporal_backend::client::Module*>(context);
           uint32_t engine = UINT32_MAX;
           UINT size = sizeof(engine);
           bool high_precision = SUCCEEDED(frame.draw.frontend->GetPrivateData(kIndependentFrontendEngine, &size, &engine))
                                 && size == sizeof(engine) && engine == 0;
           if (!high_precision) {
             size = sizeof(engine);
             high_precision = SUCCEEDED(frame.draw.frontend->GetPrivateData(temporal_backend::HOST_GUI_SEPARATE_FP16_DXGI, &size, &engine))
                              && size == sizeof(engine) && engine == temporal_backend::HOST_GUI_SEPARATE_FP16_DXGI_VERSION;
           }
           const temporal_backend::HostGuiFrameDx12 source{
               .draw = {.frontend = frame.draw.frontend, .queue = frame.draw.queue,
                        .complete_base = frame.draw.complete_base, .buffer_index = frame.draw.buffer_index},
               .clean_fx = frame.clean_fx, .layer = high_precision ? frame.working_layer : frame.layer,
               .producer_fence = frame.producer_fence,
               .reader_fence = frame.reader_fence, .value = frame.value};
           return owner->publish_host_gui12(observation, &source);
         }, .context = module.get(), .lifetime = module}, queue_tracking_active.load(std::memory_order_acquire));
    return;
  }
  if (api != reshade::api::device_api::d3d11
      || module->owns_frontend11 == nullptr || !module->owns_frontend11(frontend)) return;
  uint32_t installed_engine = UINT32_MAX;
  UINT size = sizeof(installed_engine);
  if (FAILED(frontend->GetPrivateData(kIndependentFrontendEngine, &size, &installed_engine))
      || size != sizeof(installed_engine) || installed_engine > kDlssMfgEngine
      || !IndependentFgEnabledForEngine(installed_engine)) return;
  auto color_space = reshade::api::color_space::unknown;
  {
    RuntimeTryLock lock(runtime_mutex);
    if (lock.owns_lock()) {
      const auto entry = std::ranges::find_if(present_streams, [&](const auto& candidate) {
        const auto& stream = candidate.second;
        return stream.temporal_fg_owner && stream.temporal_frontend == reinterpret_cast<uintptr_t>(frontend)
               && !stream.temporal_media_source.associated;
      });
      if (entry == present_streams.end()) return;
      const auto encoding = entry->second.temporal_source.pair.current.encoding;
      color_space = (encoding == temporal_guides::Encoding::PQ ? reshade::api::color_space::hdr10_pq
                     : encoding == temporal_guides::Encoding::SCRGB ? reshade::api::color_space::scrgb
                                                                     : reshade::api::color_space::srgb);
    } else if (module->observe_host_gui11 == nullptr) {
      return;
    }
  }
  auto* device = reinterpret_cast<ID3D11Device*>(runtime->get_device()->get_native());
  renodx::utils::directx::NativeFromReShadeProxy(&device);
  if (!fg::PinRuntimeCallback()) return;
  GuardHook([&] {
    host_gui_dx11::Overlay(runtime, frontend, module, device, reshade::internal::get_reshade_module_handle(), color_space,
                          {.data = __fg_host_gui_vertex.data(), .size = __fg_host_gui_vertex.size()},
                          {.data = __fg_host_gui_pixel.data(), .size = __fg_host_gui_pixel.size()});
  });
}

enum class StandaloneSourceTurn : uint8_t { NORMAL, BEFORE_NR, EARLY_GUIDES };

// The DLAA edit also produces FG's guides. Only the matching guided writer
// may establish an intermediate SR view. DLAA on its own keeps the direct read.
inline PresentGuideSet* SelectDlaaGuides(const PresentStream& stream, IUnknown* color, IUnknown* queue, bool d3d11) {
  const auto& source = stream.standalone_source;
  const bool shared = stream.temporal_fg_owner && !WriterUsesColorOnly(stream.temporal_fg_ui)
      && fg::input::route.ForFrontend(stream.temporal_frontend) == fg::input::Source::NEXUS
      && source.Matches(stream.temporal_frontend, reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color)),
                        source.buffer_generation, source.application_attempt, stream.temporal_epoch,
                        stream.temporal_source.pair.current.source.sequence);
  return SelectStandaloneNativeGuides(stream, color, queue, d3d11, !shared);
}

// Convert the supplied tag rectangles and vector units once. The companion
// converts depth polarity and removes the phase delta from jittered motion.
inline void BindGameGuidesDx12(temporal_backend::FrameDx12& frame, const native_fg_input::Image* motion,
                              const native_fg_input::Image* depth, const native_fg_input::Parameters& params,
                              bool jitter_known) {
  if (!motion && !depth) return;
  if (motion) {
    const auto size = motion->texture->GetDesc();
    frame.native_motion = motion->texture.Get();
    frame.motion_view_scale_x = static_cast<float>(motion->width) / static_cast<float>(size.Width);
    frame.motion_view_scale_y = static_cast<float>(motion->height) / size.Height;
    frame.motion_view_offset_x = static_cast<float>(motion->x) / static_cast<float>(size.Width);
    frame.motion_view_offset_y = static_cast<float>(motion->y) / size.Height;
    frame.motion_to_uv_x = params.pixel_units ? params.scale_x / motion->width : params.scale_x;
    frame.motion_to_uv_y = params.pixel_units ? params.scale_y / motion->height : params.scale_y;
    frame.motion_includes_jitter = params.jittered;
  }
  if (depth) {
    const auto size = depth->texture->GetDesc();
    frame.native_depth = depth->texture.Get();
    frame.depth_view_scale_x = static_cast<float>(depth->width) / static_cast<float>(size.Width);
    frame.depth_view_scale_y = static_cast<float>(depth->height) / size.Height;
    frame.depth_view_offset_x = static_cast<float>(depth->x) / static_cast<float>(size.Width);
    frame.depth_view_offset_y = static_cast<float>(depth->y) / size.Height;
    frame.native_depth_inverted = params.inverted;
  }
  frame.native_jitter_known = jitter_known;
  if (jitter_known) {
    const auto& extent = depth ? *depth : *motion;
    frame.native_jitter_u = params.jitter_x / extent.width;
    frame.native_jitter_v = params.jitter_y / extent.height;
  }
  frame.reset |= params.reset;
}

inline void BindApplicationTagsDx12(temporal_backend::FrameDx12& frame, const ordinary_sl_guides::Receipt& tags,
                                    bool force_flow, const FeatureState* native) {
  auto params = tags.parameters.value_or(native_fg_input::Parameters{});
  const auto phase = native ? LookJitter(*native) : std::nullopt;
  const bool motion = tags.motion.texture && tags.motion_compatible && !force_flow
      && (!params.jittered || tags.jitter_known || phase);
  if (motion && !params.pixel_units) {
    params.scale_x = ordinary_sl_guides::PixelScale(params.scale_x, tags.motion.width);
    params.scale_y = ordinary_sl_guides::PixelScale(params.scale_y, tags.motion.height);
    params.pixel_units = true;
  }
  if (!tags.depth_parameters) {
    params.inverted = native && (native->create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
  }
  auto* depth = tags.BoundDepth();
  BindGameGuidesDx12(frame, motion ? &tags.motion : nullptr, depth ? &tags.depth : nullptr, params, tags.jitter_known);
  if (depth) frame.native_depth = depth;
  if (phase && (!motion || !tags.jitter_known)) {
    frame.native_jitter_known = true;
    frame.native_jitter_u = (*phase)[0];
    frame.native_jitter_v = (*phase)[1];
  }
}

inline void BindStandaloneSrFields(temporal_backend::FrameDx12& frame, const FeatureState& contract,
                                   const std::shared_ptr<const StreamlineCameraFrame>& explicit_camera,
                                   PresentGuideSet::NrFields captured) {
  if (captured.motion) {
    const auto size = frame.native_motion->GetDesc();
    const auto color_size = frame.color->GetDesc();
    const bool low_resolution = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
    const float width = static_cast<float>(low_resolution ? contract.input_width : color_size.Width);
    const float height = static_cast<float>(low_resolution ? contract.input_height : color_size.Height);
    frame.motion_view_scale_x = width / static_cast<float>(size.Width);
    frame.motion_view_scale_y = height / size.Height;
    frame.motion_view_offset_x = static_cast<float>(contract.motion_x) / static_cast<float>(size.Width);
    frame.motion_view_offset_y = static_cast<float>(contract.motion_y) / size.Height;
    frame.motion_to_uv_x = contract.motion_scale_x / width;
    frame.motion_to_uv_y = contract.motion_scale_y / height;
    frame.motion_includes_jitter = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
  }
  if (captured.depth) {
    const auto size = frame.native_depth->GetDesc();
    frame.native_depth_inverted = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
    frame.depth_view_scale_x = static_cast<float>(contract.input_width) / static_cast<float>(size.Width);
    frame.depth_view_scale_y = static_cast<float>(contract.input_height) / size.Height;
    frame.depth_view_offset_x = static_cast<float>(contract.depth_x) / static_cast<float>(size.Width);
    frame.depth_view_offset_y = static_cast<float>(contract.depth_y) / size.Height;
  }
  if (!frame.native_jitter_known && LookJitter(contract)) {
    frame.native_jitter_known = true;
    frame.native_jitter_u = (explicit_camera ? explicit_camera->constants->jitter_x : contract.jitter_x)
        / contract.input_width;
    frame.native_jitter_v = (explicit_camera ? explicit_camera->constants->jitter_y : contract.jitter_y)
        / contract.input_height;
  }
  frame.reset |= (explicit_camera ? explicit_camera->constants->reset : contract.frame_reset != 0);
}

// The protocol owns the token. Select each usable field on the application's
// queue before the shared recording normalizes motion and depth for its readers.
inline void SubmitGameFgGuides(PresentStream& stream, ID3D12CommandQueue* queue, temporal_backend::FrameDx12 frame,
                               bool color_only, bool video_nr = false, fg::xefg::OrdinaryPresentAttempt attempt = {}) {
  using namespace native_fg_input;
  const auto lease = fg::input::route.Current();
  if (!lease || lease.frontend != stream.temporal_frontend || !stream.temporal_fg_owner) return;
  const auto previous = std::exchange(stream.native_input, {});
  auto packet = batch.Take(lease, stream.standalone_source.application_color);
  if (!packet || !stream.standalone_source.complete_scene || stream.temporal_media_source.associated) return;
  auto& out = stream.native_input;
  out = {.lease = lease, .epoch = frame.source_generation, .sequence = frame.source_sequence,
         .token = *packet->token, .ready = true};
  const auto params = packet->parameters.value_or(Parameters{});
  out.camera = params.camera;
  frame.reset |= params.reset || lease != previous.lease || previous.epoch != out.epoch
      || previous.sequence + 1 != out.sequence;
  stream.temporal_game_reset |= frame.reset;
  stream.standalone_explicit_camera = {};
  const auto& motion = packet->motion;
  const auto& depth = packet->depth;
  if (color_only) {
    // Tags were captured before the owner selected this frame's SR and
    // Lite passes. Only an actual reader needs a normalization submission.
    if (!motion.texture && !depth.texture) return;
    if (!video_nr && !stream.UsesPresentDlaa(attempt)
        && !(LiteAutomatic() ? AllowsLitePresent(attempt) : NeedsPresentNrGroup())) return;
  }

  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (!queue || !frame.color || FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) return;
  // UI is independent of the result of the M/D submission below.
  const auto accept_layer = [&](const Image& image) {
    // A full-size game layer can cover a smaller visible viewport. The
    // actual consumer maps that viewport after checking the color domain.
    return image.identity != stream.standalone_source.application_color && image.Ready(queue, device.Get());
  };
  if (accept_layer(packet->hudless)) out.hudless = std::move(packet->hudless);
  if (accept_layer(packet->ui)) out.ui = std::move(packet->ui);
  const auto finite = [](float value) { return std::isfinite(value) && value != sl::INVALID_FLOAT; };
  const bool jitter = packet->parameters && finite(params.jitter_x) && finite(params.jitter_y);
  const bool distinct = !motion.identity || motion.identity != depth.identity;
  const auto usable = [&](const Image& field) {
    return distinct && field.identity && field.identity != stream.standalone_source.application_color
        && field.width && field.height && field.Ready(queue, device.Get());
  };
  const bool game_motion = params.motion_compatible && finite(params.scale_x) && finite(params.scale_y)
      && params.scale_x && params.scale_y && (!params.jittered || jitter) && usable(motion);
  const bool ready_depth = GameDepthReady12(depth, motion.identity, stream.standalone_source.application_color,
                                            queue, device.Get(), true);
  std::shared_ptr<ID3D12Resource> depth_copy;
  if (ready_depth && depth.copy_on_read) {
    depth_copy = ReserveDepthCopy(pools[static_cast<size_t>(Role::DEPTH)], depth.texture.Get());
  }
  const bool game_depth = ready_depth && (!depth.copy_on_read || depth_copy);
  frame.native_motion = frame.native_depth = nullptr;
  frame.motion_includes_jitter = frame.native_jitter_known = false;
  BindGameGuidesDx12(frame, game_motion ? &motion : nullptr, game_depth ? &depth : nullptr, params, jitter);
  if (depth_copy) frame.native_depth = depth_copy.get();

  PresentGuideSet* capture = nullptr;
  std::optional<ordinary_sl_guides::Receipt> tags;
  if ((!game_motion || !game_depth) && stream.application_output) {
    // Only the current ordered SR capture may supplement this token.
    auto* sr = SelectStandaloneNativeGuides(stream, frame.color, queue, false);
    if (sr) {
      const auto* read = sr->dx12_guide_read.get();
      auto* m = game_motion ? nullptr : CapturedMotion12(*sr);
      auto* d = game_depth ? nullptr : CapturedDepth12(*sr);
      if (m && (sr->contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered)
          && !LookJitter(sr->contract)) m = nullptr;
      if ((m || d) && (!read || OrderStandaloneDx12GuideRead(*sr, queue))) {
        capture = sr;
        if (m) {
          frame.native_motion = m;
          frame.native_jitter_known = false;
        }
        if (d) frame.native_depth = d;
        BindStandaloneSrFields(frame, sr->contract, StandaloneStreamlineCamera(stream, sr, frame.color),
                               {.motion = m != nullptr, .depth = d != nullptr});
      }
    }
    tags = ordinary_sl_guides::ReadMissing(stream.application_output, queue, stream.standalone_source_begin_ns,
        stream.application_time_ns, capture ? &capture->sr_source : nullptr, frame.native_motion, frame.native_depth, false);
    if (tags && !MatchesGameTags12(*tags, lease, out.token)) tags.reset();
    if (tags) {
      const auto phase = std::array{frame.native_jitter_u, frame.native_jitter_v};
      const bool keep_phase = frame.native_motion && frame.native_jitter_known;
      BindApplicationTagsDx12(frame, *tags, false, capture ? &capture->contract : nullptr);
      if (keep_phase) {
        frame.native_jitter_known = true;
        frame.native_jitter_u = phase[0];
        frame.native_jitter_v = phase[1];
      }
    }
  }
  const InjectedCommandScope injected;
  SceneDepthTurn12 depth_turn;
  std::shared_ptr<ID3D12Resource> confirmed_scene_depth;
  GuideSubmission::NativeStates states;
  if (!frame.native_depth) confirmed_scene_depth = depth_turn.Bind(stream, queue, frame, states);
  const bool allow_estimation = TemporalGuideEstimationEnabled();
  if (!frame.native_motion && !frame.native_depth && (color_only || !allow_estimation)) return;
  GuideSubmission::ReadPoint read;
  if (game_motion) states.motion = motion.state;
  if (game_depth) {
    BindDepthState(states, depth, depth_copy);
    if (!frame.native_motion && !frame.reset) params.BindCamera(states, previous.camera);
  }
  if (tags) tags->BindStates(states, frame.native_motion, frame.native_depth);
  depth_turn.BindVelocity(stream, queue, frame, states, !PreferEstimatedMotion());
  const auto* reconstructed = confirmed_scene_depth && !PreferEstimatedMotion() && stream.scene_camera_motion12
      ? &*stream.scene_camera_motion12 : nullptr;
  auto& delivery = stream.standalone_guides;
  // Once a missing field needs the shared producer, preserve its history
  // when a complete packet returns. Supplied motion never needs optical flow.
  const bool native_only = !allow_estimation || (frame.native_motion && frame.native_depth
      && (!delivery.context || delivery.context->native_only));
  const bool video_flow = video_nr && PreferEstimatedMotion() && frame.native_motion;
  const bool need_flow = video_flow || (!native_only && !frame.native_motion);
  const bool submitted = stream.standalone_submission.Submit(queue, frame,
      {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &delivery,
      nullptr, 0, nullptr, need_flow ? RequestedTemporalNvof() : temporal_backend::NvofOptionDx12{},
      nullptr, nullptr, !native_only || video_flow ? RequestedAmdAnalysisSettings() : temporal_backend::AmdAnalysisSettings{},
      nullptr, &read, false, false, RequestedTemporalDepthPolicy(), false, false, native_only,
      &states, nullptr, video_flow, confirmed_scene_depth, video_nr, reconstructed,
      (capture ? capture->DiscoveredInputs12(frame) : temporal_backend::client::DiscoveredSr12{}),
      stream.CompositionSource(confirmed_scene_depth ? stream.standalone_depth12.source.generation : 0),
      confirmed_scene_depth ? stream.standalone_depth12.CompositionFlags() : 0u);
  depth_turn.Release();
  if (read) {
    if (game_motion) motion.MarkRead(read);
    if (game_depth) depth.MarkRead(read);
    if (capture) capture->standalone_readers.emplace_back(read.fence, read.value);
    if (tags) FinishApplicationTagsDx12(*tags, frame, nullptr, false, stream.application_output, read,
                                         submitted ? &delivery : nullptr);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgGuideSubmit", TraceLoggingLevel(5),
        TraceLoggingUInt64(lease.frontend, "Frontend"), TraceLoggingUInt64(frame.source_generation, "Epoch"),
        TraceLoggingUInt64(frame.source_sequence, "Sequence"), TraceLoggingUInt64(*packet->token, "FrameToken"),
        TraceLoggingUInt32(game_motion ? motion.texture->GetDesc().Format : DXGI_FORMAT_UNKNOWN, "MotionFormat"),
        TraceLoggingUInt32(game_depth ? depth.texture->GetDesc().Format : DXGI_FORMAT_UNKNOWN, "DepthFormat"),
        TraceLoggingUInt32(motion.state, "MotionState"), TraceLoggingUInt32(depth.state, "DepthState"),
        TraceLoggingUInt32(frame.reset, "Reset"), TraceLoggingUInt32(params.reset, "GameReset"),
        TraceLoggingUInt32(params.jittered, "Jittered"), TraceLoggingUInt32(submitted, "Submitted"),
        TraceLoggingUInt32(static_cast<bool>(read), "ReadSubmitted"),
        TraceLoggingUInt32(submitted && delivery.guides.motion_ready, "MotionReady"),
        TraceLoggingUInt32(submitted && delivery.guides.depth_ready, "DepthReady"));
  }
#endif
  if (!submitted || !read || !delivery.HasGuides(frame.source_generation, frame.source_sequence)) return;
  // A same-frame supplement can retain an earlier depth. Attribute the
  // private surface only if this submission actually supplied it.
  const bool used_game_depth = game_depth && (!depth_copy || (read.copied_depth
      && delivery.native_depth_source == reinterpret_cast<uintptr_t>(depth_copy.get())));
  if (confirmed_scene_depth) {
    stream.AttributeSceneDepth12(delivery);
  } else if (delivery.native_depth) {
    if (used_game_depth) {
      delivery.native_depth_source = depth.identity;
      delivery.native_depth_convention_known = packet->parameters && params.depth_known;
    } else if (!game_depth && capture && !(tags && tags->depth.texture)) {
      delivery.native_depth_source = capture->native_depth_source;
    }
  }
  if (delivery.HasGameMotion() && delivery.guides.motion_ready && delivery.guides.motion) {
    if (game_motion) delivery.native_motion_source = motion.identity;
    else if (capture && !(tags && tags->motion.texture)) delivery.native_motion_source = capture->native_motion_source;
  }
  if (capture && capture->dx12_guide_read) {
    stream.standalone_dx12_guides = {.frame = {out.epoch, out.sequence}, .read = capture->dx12_guide_read};
  }
  // Only the exact game packet can prove a native pair. A valid motion
  // field keeps its own phase even with a plane or a different depth owner.
  static uint64_t capture_serial = 0;
  const bool pair_ready = game_motion && used_game_depth && jitter
      && delivery.StampNativePair(++capture_serial, motion.identity, depth.identity, out.epoch, out.sequence,
                                  {params.jitter_x, params.jitter_y});
  if (game_motion && jitter && delivery.HasGameMotion() && delivery.raster_jitter_uv && !pair_ready) {
    delivery.native_jitter_pixels = {params.jitter_x, params.jitter_y};
    delivery.game_motion_phase_known = true;
  }
  ObserveStandaloneGuides(stream);
  if (params.camera && game_motion && delivery.HasGameMotion() && jitter && (!delivery.native_depth || used_game_depth)) {
    auto camera = std::make_shared<StreamlineCameraFrame>(StreamlineCameraFrame{
        .frame = static_cast<uint32_t>(out.token), .viewport = static_cast<uint32_t>(lease.context),
        .captured_ns = SteadyNowNs(), .configuration = configuration_generation.load(),
        .constants = params.camera, .confirmed = true});
    stream.standalone_explicit_camera = {.camera = std::move(camera), .frame = {out.epoch, out.sequence},
        .fence = delivery.fence.Get(), .value = delivery.value, .native_motion = delivery.native_motion_source,
        .native_depth = delivery.native_depth_source};
  }
  static std::atomic_bool logged = false;
  if (!logged.exchange(true)) {
    Log(reshade::log::level::info, "Native FG input: source=" + std::to_string(static_cast<uint32_t>(lease.source))
        + " token=" + std::to_string(out.token) + " guides submitted before Present");
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (!trace::Enabled()) return;
  TraceLoggingWrite(trace::Provider(), "NativeFgGuideDelivery", TraceLoggingLevel(5),
      TraceLoggingUInt32(static_cast<uint32_t>(lease.source), "Source"), TraceLoggingUInt64(out.token, "FrameToken"),
      TraceLoggingUInt64(lease.context, "Context"), TraceLoggingUInt64(lease.frontend, "Frontend"),
      TraceLoggingUInt64(out.epoch, "Epoch"), TraceLoggingUInt64(out.sequence, "Sequence"),
      TraceLoggingUInt64(delivery.native_motion_source, "Motion"), TraceLoggingUInt64(delivery.native_depth_source, "Depth"),
      TraceLoggingUInt64(out.hudless.identity, "Hudless"), TraceLoggingUInt64(out.ui.identity, "UI"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(delivery.guides.motion), "DeliveredMotion"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(delivery.guides.depth), "DeliveredDepth"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(read.fence.Get()), "Fence"), TraceLoggingUInt64(read.value, "Value"));
#endif
}

// Optional game layers have their own demand and lifetime. Their absence
// never changes the source protocol or the motion/depth preparation path.
inline void ObserveStandaloneLayers(reshade::api::command_queue* queue, reshade::api::swapchain* chain, bool independent) {
  if (!queue || !chain || !queue->get_device() || queue->get_device()->get_api() != reshade::api::device_api::d3d12
      || (!independent && !PresentSrRequested() && !bridge::IsCarrierProcess()
          && !scene_layers::watching.load(std::memory_order_relaxed))) return;
  RuntimeLock lock(runtime_mutex);
  const auto entry = present_streams.find(chain);
  if (entry == present_streams.end()) return;
  auto& stream = entry->second;
  auto& layers = stream.discovered_layers;
  const auto epoch = stream.temporal_epoch;
  const auto sequence = stream.temporal_source.pair.current.source.sequence;
  const auto& native = stream.native_input;
  // Keep the application-domain picture. The output pass reports the
  // actual transfer to replay on it when the FG consumer needs one.
  const bool layer_fg = independent && stream.temporal_fg_layers
      && !(stream.temporal_video_input.width && video::OutputRequested());
  const bool layer_sr = stream.present_sr == PresentSrChoice::DLAA
      || (stream.temporal_video_input.width && video::CarrierSrRequested());
  if (!scene_feed::Enabled() || (!layer_fg && !layer_sr) || stream.temporal_media_source.associated) {
    layers.reset();
    return;
  }
  auto* commands = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
  renodx::utils::directx::NativeFromReShadeProxy(&commands);
  const auto buffer = chain->get_current_back_buffer().handle;
  auto* color = reinterpret_cast<ID3D12Resource*>(buffer);
  renodx::utils::directx::NativeFromReShadeProxy(&color);
  if (!commands || !color) return;
  if (native.Matches(stream.temporal_frontend, epoch, sequence) && native.hudless.FitsLayer(color->GetDesc())) {
    layers.reset();
    return;
  }
  if (layers && (layers->generation != scene_feed::Generation() || (layers->work.queue && layers->work.queue.Get() != commands))) {
    layers.reset();
  }
  // A Carrier renders a completed game image. Its own draws cannot
  // reveal where the source game started to composite the interface.
  const bool carrier = bridge::IsCarrierProcess();
  if (!layers) {
    layers = std::make_unique<scene_layers::Stream>();
    if (!carrier) layers->Watch(chain);
  }
  bool nothing_over = false;
  auto copy = carrier ? scene_layers::Snapshot{} : layers->Take(buffer, nothing_over);
  const auto owner = ordinary_present_attempts.find(chain);
  if (!stream.temporal_source_new || stream.temporal_source_pending || !sequence
      || owner == ordinary_present_attempts.end() || !owner->second.pre_effects_full_color) return;
  layers->images = {};
  bridge::SceneDeliveryEx* extra = nullptr;
  scene_feed::layer_rule::Sample staged_rule;
  if (carrier) {
    const auto source = bridge::ReadSourceIdentity();
    if (!source || source->editing || source->redraw) return;
    const bridge::DepthKey key{source->generation, source->sequence, source->display_epoch};
    auto* tagged = bridge::CurrentSceneLayer(key);
    extra = tagged ? &tagged->sample.delivery : bridge::CurrentSceneEx(key);
    if (tagged) staged_rule = tagged->layer;
    if (!extra || !renodx::utils::directx::SameNativeObject(extra->scene.depth.application_color, color)
        || !renodx::utils::directx::SameNativeObject(extra->scene.depth.queue, commands)) return;
    extra->hudless_requested = true;
    nothing_over = extra->NothingOver();
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  bool layer_submitted = false;
  const auto trace_layer = [&] {
    if (carrier || !temporal_backend::xefg_stage_timing::Enabled()) return;
    const auto* const probe = layer_submitted ? layers->detector.get() : nullptr;
    const auto* const held = copy ? copy->image.Get() : nullptr;
    const auto& observed = layers->probe;
    char last[768]{}, input[768]{}, tracked[640]{};
    observed.pass.Describe(last);
    observed.input.Describe(input);
    size_t used = 0;
    for (const auto& item : layers->tracked_inputs) {
      if (!item.id || used >= sizeof(tracked)) break;
      const auto added = std::snprintf(tracked + used, sizeof(tracked) - used,
          "%sid=%llu fmt=%u score=%u clear=%u laid=%u solid=%u filled=%u", used ? " | " : "",
          item.id, unsigned(item.format), item.score, unsigned(item.draws.cleared), item.draws.laid,
          item.draws.solid, item.draws.filled);
      if (added < 0) break;
      used += static_cast<size_t>(added);
    }
    TraceLoggingWrite(temporal_backend::xefg_stage_timing::Provider(), "SceneLayerDx12Take", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(probe), "Detector"),
        TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
        TraceLoggingUInt64(buffer, "ApplicationColor"), TraceLoggingUInt32(color->GetDesc().Format, "ColorFormat"),
        TraceLoggingUInt32(static_cast<UINT>(layers->origin), "Origin"), TraceLoggingBool(nothing_over, "Quiet"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(held), "Candidate"),
        TraceLoggingUInt32(held ? copy->image->GetDesc().Format : DXGI_FORMAT_UNKNOWN, "CandidateFormat"),
        TraceLoggingBool(layer_submitted, "Submitted"),
        TraceLoggingString(probe ? (layers->reused ? "confirmed" : probe->Reason()) : "", "Reason"),
        TraceLoggingBool(!layers->reused && probe && probe->Spread(), "Spread"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(layers->images.hudless.texture.Get()), "Handoff"),
        TraceLoggingString(last, "LastWrite"), TraceLoggingString(input, "InputWrite"),
        TraceLoggingString(tracked, "TrackedInputs"), TraceLoggingString(observed.route, "Route"),
        TraceLoggingUInt64(observed.queue, "Queue"), TraceLoggingUInt64(observed.prior_queue, "PriorQueue"),
        TraceLoggingBool(observed.local.drawn, "LocalDrawn"), TraceLoggingBool(observed.local.replaced, "LocalReplaced"),
        TraceLoggingBool(observed.local.lost, "LocalLost"), TraceLoggingBool(observed.local.saved, "LocalSaved"),
        TraceLoggingUInt32(observed.local.over, "LocalOver"), TraceLoggingBool(observed.prior.drawn, "PriorDrawn"),
        TraceLoggingBool(observed.prior.scene, "PriorScene"), TraceLoggingBool(observed.prior.saved, "PriorSaved"),
        TraceLoggingUInt32(observed.prior.over, "PriorOver"), TraceLoggingBool(observed.final_frame.drawn, "Drawn"),
        TraceLoggingBool(observed.final_frame.scene, "Scene"), TraceLoggingBool(observed.final_frame.saved, "Saved"),
        TraceLoggingUInt32(observed.final_frame.over, "Over"), TraceLoggingBool(observed.uncertain, "Uncertain"));
  };
#endif
  if (!copy && (!extra || !extra->hudless)) {
    if (nothing_over) layers->Quiet(epoch, sequence);
    if (layers->detector && layers->work.fence) layers->detector->Retire(layers->work.fence->GetCompletedValue(), sequence);
#if defined(NR_NEXUS_DEV_CONTROL)
    trace_layer();
#endif
    return;
  }
  queue->flush_immediate_command_list();
  fg::xefg::WithOrdinaryPresentCommit(owner->second.event_access, [&] {
    const auto route = carrier ? scene_feed::database::Route::BRIDGE : scene_feed::database::Route::PROCESS;
    if (!layers->Record(commands, color, copy, epoch, sequence, extra ? extra->hudless : nullptr, staged_rule, route)) return false;
#if defined(NR_NEXUS_DEV_CONTROL)
    layer_submitted = true;
#endif
    if (extra) {
      // The detector sees the difference, but only the source knows the
      // final draw and its inputs. Keep the Carrier out of draw discovery.
      if (extra->hudless && !layers->reused && !layers->images.hudless.texture && layers->detector->Spread()) {
        extra->layer = bridge::SceneDeliveryEx::REDRAW;
      }
      // Record submitted the read even if it could not signal its tail.
      // Let the same slot recovery cover that case, including training frames.
      const auto& work = layers->work;
      extra->value = UINT64_MAX;
      if (work.signaled == work.submitted && SUCCEEDED(work.fence.CopyTo(&extra->completion))) {
        extra->value = work.submitted;
      }
    }
    return true;
  });
#if defined(NR_NEXUS_DEV_CONTROL)
  trace_layer();
#endif
}

inline void RecordStandaloneD3DSource(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                                      StandaloneSourceTurn turn = StandaloneSourceTurn::NORMAL) {
  using renodx::utils::directx::NativeFromReShadeProxy;
  using renodx::utils::directx::NativeIdentity;
  if (queue == nullptr || swapchain == nullptr || queue->get_device() == nullptr
      || queue->get_device() != swapchain->get_device() || swapchain->get_back_buffer_count() == 0) return;
  const auto api = queue->get_device()->get_api();
  const bool bridged = api == reshade::api::device_api::d3d11;
  const bool before_nr = turn == StandaloneSourceTurn::BEFORE_NR;
  const bool early_guides = turn == StandaloneSourceTurn::EARLY_GUIDES;
  if (api != reshade::api::device_api::d3d12 && (!bridged || !before_nr)) return;
  const bool fg_requested = IndependentFgEnabledForEngine(independent_fg_startup_engine.load(std::memory_order_acquire));
  const auto video_chain = reinterpret_cast<IDXGISwapChain*>(swapchain->get_native());
  const bool video_guides = early_guides && video::UsesGuides(video_chain) && video::Attached(video_chain);
  const bool game_input = !bridged && fg::input::route.ForFrontend(static_cast<uintptr_t>(swapchain->get_native()))
      != fg::input::Source::NEXUS;
  if (game_input && !early_guides && !before_nr) return;
  if ((before_nr && (!EffectiveNativeDlaaEnabled() || !hooks_enabled.load(std::memory_order_relaxed)))
      || (!before_nr && !fg_requested && !video_guides)) return;
  const auto application_attempt = CurrentOrdinaryPresentAttempt(swapchain);
  if (before_nr) {
    // Do not start the bridge or acquire an NGX turn for an image that
    // already went through an upstream temporal pass.
    RuntimeLock lock(runtime_mutex);
    const auto entry = present_streams.find(swapchain);
    if (entry == present_streams.end() || !entry->second.UsesPresentDlaa(application_attempt)) return;
  }
  ID3D11DeviceContext* dx11 = nullptr;
  std::optional<BridgeDeviceLock> dx11_section;
  if (bridged) {
    dx11 = reinterpret_cast<ID3D11DeviceContext*>(queue->get_native());
    NativeFromReShadeProxy(&dx11);
    if (dx11 == nullptr || EnsureBridgeUp(dx11, false) != kBridgeReady) return;
    dx11_section.emplace(dx11);
    if (!dx11_section->OwnsSection()) {
      // The application's own immediate Present of a SINGLETHREADED
      // device is already serialized by its D3D11 creation contract.
      // This bridge turn is synchronous; do not require the multithread
      // interface that those devices do not expose.
      Microsoft::WRL::ComPtr<ID3D11Device> application_device;
      dx11->GetDevice(&application_device);
      if (!application_device || !dx11_context_state::Flags(application_device.Get())) return;
    }
  }
  std::optional<ngx_serial::PresentTurn> dlaa_turn;
  if (before_nr) {
    // ReShade owns the presenting queue here. An in-flight SR startup must
    // not spend the normal NR turn's wait budget on every unchanged frame.
    dlaa_turn.emplace(true, std::chrono::milliseconds::zero());
  }
  RuntimeLock lock(runtime_mutex);
  const auto entry = present_streams.find(swapchain);
  if (entry == present_streams.end()) return;
  auto& stream = entry->second;
  const bool dlaa_requested = stream.UsesPresentDlaa(application_attempt);
  if ((before_nr && !dlaa_requested) || (early_guides && dlaa_requested && !game_input)) return;
  const bool frayxel = stream.temporal_fg_ui.installed_engine == ui::independent_fg_panel::Engine::NVIDIA_DLSS_MFG
      && stream.temporal_fg_ui.dlss && stream.temporal_fg_ui.dlss->model == ui::independent_fg_panel::kDlssMfgFrayxelModel;
  const bool fg_guides = stream.temporal_fg_owner && !WriterUsesVfg(stream.temporal_fg_ui) && !frayxel;
  const bool native_color = frayxel && game_input && early_guides && stream.temporal_fg_owner;
  if (!before_nr && !video_guides && !native_color && (WriterUsesVfg(stream.temporal_fg_ui) || frayxel)) return;
  const auto owner = ordinary_present_attempts.find(swapchain);
  const bool xefg = stream.temporal_frontend != 0
      && stream.temporal_frontend == standalone_xefg_frontend.load(std::memory_order_acquire);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (game_input && early_guides) {
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      const auto color = swapchain->get_current_back_buffer().handle;
      const auto output = output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain), color);
      const auto physical = output_framerate::MatchPresentColorOwner(output, color);
      const auto active_input = fg::input::route.Current();
      const auto input_owner = output_framerate::MatchNativeSwapchain(active_input.frontend);
      TraceLoggingWrite(trace::Provider(), "NativeFgPresentOwner", TraceLoggingLevel(5),
          TraceLoggingUInt64(stream.temporal_frontend, "Frontend"), TraceLoggingUInt64(color, "Buffer"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(
              renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(color))), "BufferIdentity"),
          TraceLoggingUInt64(output.view, "OutputView"), TraceLoggingUInt64(physical.generation, "PhysicalGeneration"),
          TraceLoggingUInt64(physical.swapchain, "PhysicalSwapchain"), TraceLoggingUInt64(input_owner.generation, "InputOwner"),
          TraceLoggingUInt64(active_input.frontend, "InputFrontend"), TraceLoggingUInt64(active_input.generation, "InputGeneration"),
          TraceLoggingUInt64(output.generation, "Output"), TraceLoggingUInt64(stream.application_output.generation, "Observed"),
          TraceLoggingUInt64(stream.application_sequence, "Sequence"), TraceLoggingUInt32(stream.temporal_fg_owner, "Own"),
          TraceLoggingUInt64(application_attempt.serial, "Attempt"),
          TraceLoggingUInt32(owner != ordinary_present_attempts.end() && owner->second.pre_effects_full_color, "Full"),
          TraceLoggingUInt32(owner != ordinary_present_attempts.end() && owner->second.event_access.allowed, "Access"));
    }
    native_fg_input::TracePending(stream.temporal_frontend, stream.temporal_epoch,
                                 stream.temporal_source.pair.current.source.sequence,
                                 stream.standalone_source.application_color);
  }
#endif
  if (early_guides) {
    if (!application_attempt || owner == ordinary_present_attempts.end() || owner->second.attempt != application_attempt
        || owner->second.output != stream.application_output || !owner->second.pre_effects_full_color
        || (!video_guides && ((!fg_guides && !native_color) || stream.temporal_frontend == 0))
        || (video_guides && !stream.standalone_source.complete_scene)
        || stream.temporal_media_source.associated) return;
  }
  if (before_nr) {
    stream.dlaa.owner_attempt = application_attempt.serial;
    stream.dlaa.written = false;
    stream.prepared_dlaa_amd_analysis = {};
    stream.dlaa.status = {.result = native_dlaa::Result::UNSUPPORTED, .reason = "output_has_no_color_access"};
  }
  if (!stream.temporal_source_new || stream.temporal_source_pending
      || (turn != StandaloneSourceTurn::NORMAL && stream.temporal_delivery.edited)) {
    if (before_nr) {
      stream.dlaa.status = {.result = native_dlaa::Result::BUSY, .reason = "current_source_unconfirmed"};
    }
    return;
  }
  if (!before_nr && !stream.temporal_fg_owner && !stream.temporal_provider_consumer && !video_guides) return;
  const auto& pair = stream.temporal_source.pair;
  const auto sequence = pair.current.source.sequence;
  const bool game_guides = before_nr && !bridged && game_input
      && stream.native_input.Matches(stream.temporal_frontend, stream.temporal_epoch, sequence)
      && stream.standalone_guides.HasGuides(stream.temporal_epoch, sequence);
  const bool game_packet = game_input && stream.native_input.Matches(stream.temporal_frontend, stream.temporal_epoch, sequence);
  if (!native_color && !game_guides && (!game_input || game_packet)
      && (stream.standalone_guides.HasSuppliedGuides(stream.temporal_epoch, sequence)
          || (!video_guides && !game_input && stream.temporal_delivery.HasSuppliedGuides(stream.temporal_epoch, sequence)))) return;
  const auto space = (pair.current.encoding == temporal_guides::Encoding::PQ      ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                      : pair.current.encoding == temporal_guides::Encoding::SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                  : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  ID3D12CommandQueue* native_queue = nullptr;
  ID3D12Resource* color = nullptr;
  ID3D11Texture2D* color11 = nullptr;
  if (bridged) {
    if (bridge_state.load(std::memory_order_acquire) != BridgeState::kUp || bridge.context_native != dx11
        || bridge.context11 == nullptr || bridge.fence_done12 == nullptr
        || bridge_device_removed.load(std::memory_order_acquire)
        || bridge_tripped.load(std::memory_order_acquire)) return;
    native_queue = bridge.queue;
    color11 = reinterpret_cast<ID3D11Texture2D*>(swapchain->get_current_back_buffer().handle);
    NativeFromReShadeProxy(&color11);
    if (color11 == nullptr) return;
  } else {
    native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    NativeFromReShadeProxy(&native_queue);
    color = reinterpret_cast<ID3D12Resource*>(swapchain->get_current_back_buffer().handle);
    NativeFromReShadeProxy(&color);
    if (color == nullptr) return;
  }
  if (native_queue == nullptr) return;
  if (early_guides && (owner->second.queue != reinterpret_cast<uintptr_t>(NativeIdentity(native_queue))
                     || owner->second.backbuffer != reinterpret_cast<uintptr_t>(NativeIdentity(color)))) return;
  temporal_backend::FrameDx12 frame{
      .color = color, .color_state = D3D12_RESOURCE_STATE_PRESENT, .color_space = space,
      .source_generation = stream.temporal_epoch, .source_sequence = sequence, .reset = !pair.continuous,
      .visible_x = pair.current.region.x, .visible_y = pair.current.region.y,
      .visible_width = pair.current.region.width, .visible_height = pair.current.region.height};
  const bool video_nr = video_guides && video::OwnsNr();
  if (game_input && early_guides && !game_packet && (fg_guides || native_color)) {
    queue->flush_immediate_command_list();
    fg::xefg::WithOrdinaryPresentCommit(owner->second.event_access, [&]() {
      SubmitGameFgGuides(stream, native_queue, frame, native_color, video_guides, application_attempt);
      return stream.native_input.Matches(stream.temporal_frontend, stream.temporal_epoch, sequence);
    });
    // A Frayxel token authorizes color only. An attached video reader
    // still needs its own inputs if the game supplied no usable pair.
    if (!video_guides || stream.standalone_guides.HasSuppliedGuides(stream.temporal_epoch, sequence)) return;
  }
  if (game_packet && early_guides && !video_guides) return;
  const bool guide_turn = !before_nr;
  const auto have = guide_turn ? SubmittedStandaloneFields(stream, sequence, !game_input && !video_guides)
                               : PresentGuideSet::NrFields{};
  if (have.motion && have.depth) return;
  auto* native_guides = bridged || game_guides ? nullptr
      : before_nr ? SelectDlaaGuides(stream, color, native_queue, false)
                  : SelectStandaloneNativeGuides(stream, color, native_queue, false, video_guides && !fg_guides);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (!bridged && !before_nr) {
    GuardHook([&] { TraceDx12GuideDecision(stream, color, native_queue, native_guides, "StandaloneFG"); });
  }
#endif
  const bool native_only = !TemporalGuideEstimationEnabled();
  // A failed late NR receipt cannot show that the application color was
  // untouched. Start estimation only at an entry that owns the unedited S.
  const bool virtual_view = xefg && !bridged && (early_guides || before_nr) && native_guides == nullptr
      && CanEstimateStandaloneFrame(stream, NativeIdentity(reinterpret_cast<IUnknown*>(queue->get_device()->get_native())), false);
  const auto* private_guides = (native_guides != nullptr ? native_guides->dx12_guide_read.get() : nullptr);
  const bool force_flow = PreferEstimatedMotion();
  if (native_guides != nullptr) {
    // A non-readable depth view must leave the depth role open to a tag
    // or a scene copy, without throwing away the SDK's motion.
    if (!force_flow && !have.motion) frame.native_motion = CapturedMotion12(*native_guides);
    if (!have.depth) frame.native_depth = CapturedDepth12(*native_guides);
  }
  // Only these fields have the SR viewport, units and reader. Tags and
  // Carrier can complete this same frame in different coordinate spaces.
  const PresentGuideSet::NrFields sr_fields12{frame.native_motion != nullptr, frame.native_depth != nullptr};
  const auto& observed_depth = stream.standalone_depth12;
  const bool ordinary_dlaa = before_nr && dlaa_requested && stream.ordinary_depth_owner
      && owner != ordinary_present_attempts.end() && owner->second.attempt == application_attempt;
  std::optional<ordinary_sl_guides::Receipt> sl_tags;
  if (!bridged && !game_guides) {
    sl_tags = ordinary_sl_guides::ReadMissing(stream.application_output, native_queue, stream.standalone_source_begin_ns,
        stream.application_time_ns, native_guides ? &native_guides->sr_source : nullptr,
        have.motion || frame.native_motion, have.depth || frame.native_depth, force_flow);
    const auto& prior = stream.standalone_guides;
    if (sl_tags && have.Any() && prior.HasGuides(stream.temporal_epoch, sequence)) {
      // ReadMissing omitted the already submitted role from this lookup.
      const temporal_backend::client::Delivery::StreamlineTag incoming{sl_tags->key.viewport, sl_tags->key.frame};
      if ((sl_tags->depth.texture && prior.motion_tag && prior.motion_tag->Conflicts(incoming))
          || (sl_tags->motion.texture && prior.depth_tag && prior.depth_tag->Conflicts(incoming))) sl_tags.reset();
    }
    if (sl_tags) BindApplicationTagsDx12(frame, *sl_tags, force_flow, native_guides ? &native_guides->contract : nullptr);
  }
  const bool depth_supplied = frame.native_depth != nullptr;
  const bool need_depth = !depth_supplied && !have.depth && !game_guides && !bridged && (fg_guides || before_nr || video_guides);
  temporal_backend::client::GuideSubmission::NativeStates shader_read_states;
  const bool need_motion = !have.motion && !frame.native_motion && !force_flow && !game_guides && !bridged
      && (fg_guides || before_nr || video_guides);
  bridge::SceneDelivery* carrier_scene = nullptr;
  auto* carrier = need_depth || need_motion ? stream.carrier_depth12.Current(&carrier_scene) : nullptr;
  const bool carrier_bound = shader_read_states.BindCarrier(carrier, frame, carrier_scene, need_motion, need_depth, have.motion);
  const bool carrier_depth = carrier_bound && frame.native_depth == carrier->image && frame.native_depth;
  if (native_only && !before_nr) {
    if ((!stream.temporal_fg_owner && !video_guides) || stream.temporal_media_source.associated) return;
    if (!carrier_bound && !have.motion && !sl_tags && (!native_guides || !native_guides->dx12_full_sr_output)) return;
  }
  if (need_depth && !carrier_depth && observed_depth) {
    frame.native_depth = ordinary_dlaa ? ResolveOrdinaryDepth12(stream, owner->second, native_queue, frame)
        : ResolveSceneDepth12(stream, native_queue, frame);
    if (frame.native_depth) frame.native_depth_inverted = observed_depth.source.reversed;
  }
  // A partial SDK read remains usable after effects, but the edited color
  // cannot supply a missing motion field.
  const bool edited_scene = turn == StandaloneSourceTurn::NORMAL && (stream.temporal_delivery.edited
      || (owner != ordinary_present_attempts.end() && owner->second.attempt == application_attempt
          && !owner->second.AllowsSceneEstimation()));
  const bool depth_only = have.motion && !frame.native_motion;
  if (!frame.native_motion && !frame.native_depth
      && (edited_scene || depth_only || (guide_turn && (stream.standalone_guides.HasGuides(stream.temporal_epoch, sequence)
          || (!game_input && !video_guides && stream.temporal_delivery.HasGuides(stream.temporal_epoch, sequence)))))) return;
  if (have.depth) frame.want_estimated_depth = false;
  const bool partial_native = (frame.native_motion != nullptr) != (frame.native_depth != nullptr);
  if (early_guides && !video_guides && !native_only && xefg && !virtual_view && !partial_native && !sl_tags
      && enabled.load(std::memory_order_relaxed) && hook_point.load(std::memory_order_relaxed) == kHookPresent) return;
  const auto explicit_camera = StandaloneStreamlineCamera(stream, native_guides, color);
  if (native_guides != nullptr) {
    BindStandaloneSrFields(frame, native_guides->contract, explicit_camera, sr_fields12);
  }
  scene_feed::render::Target raster_target;
  bool game_jitter = frame.native_jitter_known;
  if (before_nr && scene_feed::Enabled()) {
    if (bridged && stream.scene_fields) {
      const auto& fields = *stream.scene_fields;
      if (fields.depth) raster_target = {fields.depth_id, fields.width, fields.height};
      game_jitter |= fields.jitter_known;
    } else if (!bridged && observed_depth) {
      const auto& depth = observed_depth.source;
      raster_target = {depth.surface.depth_resource, depth.width, depth.height, depth.surface.depth_owner};
      game_jitter |= stream.scene_phase12.has_value();
    }
  }
  struct EditTurn {
    native_dlaa::StreamDx12* stream = nullptr;
    scene_feed::render::Raster raster, previous;
    bool game_jitter = false;
    native_dlaa::RuntimeDx12* runtime = nullptr;
    uint64_t id = 0;
    float interval_ms = 0.f;
    DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    int preset = 0;
    bool recorded = false;
    bool reset_ordinary_depth = false;
    bool ordinary_depth = false;
    scene_layers::SrTurn layers;
    Microsoft::WRL::ComPtr<ID3D12Fence> layer_fence;
    uint64_t layer_value = 0;
  };
  EditTurn edit_turn;
  temporal_backend::client::SceneEditDx12 edit;
  if (before_nr) {
    auto& dlaa = stream.dlaa;
    auto* application_queue = (bridged ? NativeIdentity(dx11) : NativeIdentity(native_queue));
    auto* application_color = (bridged ? NativeIdentity(color11) : NativeIdentity(color));
    if (!application_attempt || owner == ordinary_present_attempts.end() || owner->second.attempt != application_attempt
        || owner->second.output != stream.application_output) {
      dlaa.status.reason = "current_color_turn_unconfirmed";
      return;
    }
    if (!owner->second.pre_effects_full_color) {
      dlaa.status.reason = "pre_effects_full_color_unavailable";
      return;
    }
    if (!owner->second.AdmitsNativeDlaa()
        || stream.temporal_media_source.associated || OtherFgOwnsTemporalOutput(stream.application_output)) {
      dlaa.status.reason = "current_color_owned_elsewhere";
      return;
    }
    if (owner->second.queue != reinterpret_cast<uintptr_t>(application_queue)
        || owner->second.backbuffer != reinterpret_cast<uintptr_t>(application_color)) {
      dlaa.status.reason = "current_color_identity_mismatch";
      return;
    }
    // ReShade writes the exact native value to this chain only after a successful SetColorSpace1.
    // Its public color enum no longer distinguishes full from studio range.
    constexpr GUID kReShadeSwapchainColorSpace{
        0x018b57e4, 0x1493, 0x4953, {0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x05, 0xe5}};
    auto dlaa_color_space = space;
    if (auto* chain = reinterpret_cast<IDXGISwapChain*>(swapchain->get_native()); chain != nullptr) {
      DXGI_COLOR_SPACE_TYPE tagged_space{};
      UINT bytes = sizeof(tagged_space);
      if (SUCCEEDED(chain->GetPrivateData(kReShadeSwapchainColorSpace, &bytes, &tagged_space))
          && bytes == sizeof(tagged_space)) {
        dlaa_color_space = tagged_space;
      }
    }
    Microsoft::WRL::ComPtr<ID3D12Device> actual_device;
    if (FAILED(native_queue->GetDevice(IID_PPV_ARGS(&actual_device)))) return;
    auto* native_device = actual_device.Get();
    if (NativeFromReShadeProxy(&native_device)) actual_device = native_device;
    if (dlaa.output != nullptr && dlaa.output->device != actual_device.Get()) dlaa.Retire();
    if (dlaa.output == nullptr) {
      std::shared_ptr<native_dlaa::SessionDx12> session;
      if (bridged) {
        if (bridge.dlaa_session == nullptr) {
          bridge.dlaa_session = std::make_shared<native_dlaa::SessionDx12>();
        }
        session = bridge.dlaa_session;
      } else {
        const auto* identity = renodx::utils::directx::NativeIdentity(actual_device.Get());
        if (identity == nullptr) return;
        session = native_dlaa::SessionDx12::ForDevice(identity);
        if (!session) return;
      }
      using Output = native_dlaa::StreamDx12::Output;
      dlaa.output = std::shared_ptr<Output>(new Output{
          .session = std::move(session), .device = actual_device.Get(),
          .report_release_failure = +[](const native_dlaa::Status& failure) noexcept {
            GuardHook([&] {
              Log(reshade::log::level::warning, std::string("DLAA: ") + failure.reason
                  + " SDK=" + std::to_string(static_cast<uint32_t>(failure.sdk)));
            });
          }}, Output::Retire);
    }
    auto& session = *dlaa.output->session;
    native_dlaa::Status state{.result = native_dlaa::Result::BUSY, .reason = "official_sr_preparing"};
    auto* runtime = session.Read(&state);
    if (runtime == nullptr && state.result == native_dlaa::Result::BUSY && dlaa_turn->owns()
        && !session.Started() && fg::PinRuntimeCallback()) {
      const auto identity = renodx::utils::directx::NativeIdentity(actual_device.Get());
      const auto& symbols = NgxLoaderView();
      auto* recording_device = actual_device.Get();
      // A private SL device is an independent NGX producer. It may be
      // running without any game SR calls (including a DX11 bridge).
      const bool hosted = temporal_backend::standalone_xefg::streamline::Host::UsesNgxDevice(recording_device);
      bool verified_core = hosted && symbols.core;
      bool waiting_for_proxy = false;
      if (!hosted && !bridged && symbols.core != nullptr) {
        for (auto& [handle, contract] : create_contracts) {
          if (!contract.source_type_confirmed || contract.source_generation == 0
              || contract.source_device12_identity.Get() != identity || contract.source_recording_device12 == nullptr) continue;
          if (contract.source_recording_device12 != actual_device.Get()) {
            if (contract.source_recording_device12 != dlaa.output->recording_device.Get()) {
              contract.waiting_dlaa_output = dlaa.output;
              waiting_for_proxy = true;
              continue;
            }
            recording_device = dlaa.output->recording_device.Get();
          }
          verified_core = true;
          break;
        }
      }
      // The bridge D12 device is ours even if an unrelated game D11 NGX
      // session exists. Only an observed initialization of this device is borrowed.
      const bool cold_device = bridged || symbols.core == nullptr;
      if (verified_core || cold_device) {
        session.Start({.device = recording_device, .game_core = (verified_core ? symbols.core : nullptr),
                       .owns_device_startup = cold_device && !verified_core, .application_data = AddonDirectory(),
                       .identify_device = +[](IUnknown* device) noexcept -> const void* { return NativeIdentity(device); },
                       .may_initialize = (bridged ? nullptr : +[] { return FindNgxCoreModule() == nullptr; }),
                       .keep_initialized_device = bridged, .initialize_if_missing = cold_device && !verified_core,
                       .owned_log = (bridged ? nullptr : &sr::ReceiveNgxLog)});
      } else if (waiting_for_proxy) {
        state = {.result = native_dlaa::Result::BUSY, .reason = "game_sr_recording_device_pending"};
      } else {
        state = {.result = native_dlaa::Result::UNSUPPORTED, .reason = "game_sr_session_unconfirmed"};
      }
    }
    if (dlaa.output->recording_device != nullptr
        && (runtime != nullptr || state.result != native_dlaa::Result::BUSY || session.Started())) {
      dlaa.output->recording_device.Reset();
    }
    dlaa.status = state;
    if (runtime == nullptr) return;
    if (!dlaa_turn->owns()) {
      dlaa.status = {.result = native_dlaa::Result::BUSY, .reason = "ngx_busy"};
      return;
    }
    // The current output's real extent and transfer are known before its
    // optical flow/depth are ready. Feature Create itself consumes no frame.
    const auto preset = sr::ResolveSettings(sr::ReadSettings(), sr::GameMode::NATIVE_AA).preset;
    const auto configuration = native_dlaa::PresentDx12::FeatureConfiguration(
        frame.visible_width, frame.visible_height,
        dlaa_color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
            || dlaa_color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
            || dlaa_color_space == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020,
        false, {.preset = preset});
    if (!dlaa.output->preparation.Matches(runtime, configuration, native_queue)) {
      dlaa.Retire();
      return;
    }
    if (dlaa.output->prepare_needed) {
      dlaa.status = dlaa.output->preparation.Start(runtime, configuration, native_queue, dlaa.output->session);
    }
    edit_turn = {.stream = &dlaa, .raster = stream.scene_render.Applied(raster_target.depth),
                 .previous = stream.scene_render.Previous(raster_target.depth), .game_jitter = game_jitter,
                 .runtime = runtime, .id = application_attempt.serial,
                 .interval_ms = stream.application_interval_ms, .color_space = dlaa_color_space, .preset = preset};
    if (color) {
      const auto shape = color->GetDesc();
      edit_turn.layers.Begin(stream, actual_device.Get(), native_queue, shape, shape);
    } else if (color11) {
      D3D11_TEXTURE2D_DESC shape{};
      color11->GetDesc(&shape);
      const D3D12_RESOURCE_DESC target{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = shape.Width, .Height = shape.Height, .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = native_dlaa::internal::RawColorFormat(shape.Format), .SampleDesc = {1, 0}};
      edit_turn.layers.Begin(stream, actual_device.Get(), native_queue, target, target);
    }
    edit = {.context = &edit_turn, .recording_device = runtime->device.Get(),
        .record = +[](void* context, ID3D12CommandQueue* owner, const temporal_backend::FrameDx12& source,
                      const temporal_backend::OutputDx12& guides, temporal_backend::MotionSourceDx12 provenance,
                      temporal_backend::client::DepthBindingDx12) noexcept {
          auto& turn = *static_cast<EditTurn*>(context);
          auto& stream = *turn.stream;
          // Supplied motion was already normalized to unjittered UV. Keep the
          // sample phase in the DLAA color's pixel domain, exactly once.
          const bool native_motion = provenance == temporal_backend::MotionSourceDx12::NATIVE;
          turn.game_jitter |= source.native_jitter_known;
          const bool own = turn.raster && !turn.game_jitter;
          const bool measured = own || (native_motion && source.native_jitter_known);
          const float phase_u = own ? turn.raster.u : source.native_jitter_u;
          const float phase_v = own ? turn.raster.v : source.native_jitter_v;
          native_dlaa::ContextDx12* pending_feature = nullptr;
          auto** ready_feature = stream.output->preparation.CompletedFeature();
          auto material_source = source;
          if (turn.ordinary_depth && !PresentStream::NormalizedOrdinaryDepth12(
                  guides, source.native_depth, source.visible_width, source.visible_height)) return false;
          material_source.reset |= turn.reset_ordinary_depth || turn.raster.mixed || (own && !turn.previous);
          material_source.color_space = turn.color_space;
          const auto record = stream.output->edit.Record(turn.runtime,
              {.commands = source.commands, .queue = owner, .source = &material_source, .guides = &guides,
               .shaders = {.prepare = {.data = __temporal_native_dlaa_prepare.data(), .size = __temporal_native_dlaa_prepare.size()},
                           .vertex = {.data = __temporal_native_dlaa_vertex.data(), .size = __temporal_native_dlaa_vertex.size()},
                           .pixel = {.data = __temporal_native_dlaa_pixel.data(), .size = __temporal_native_dlaa_pixel.size()}},
               .rtv_format = native_dlaa::internal::RawColorFormat(source.color->GetDesc().Format),
               .motion_source = provenance,
               .jitter = measured ? native_dlaa::FrameJitterDx12::MEASURED : native_dlaa::FrameJitterDx12::EXPERIMENTAL_ZERO,
               .recording = turn.id, .jitter_x = phase_u * source.visible_width,
               .jitter_y = phase_v * source.visible_height, .delta_ms = turn.interval_ms,
               .viewport_shifted = own,
               .raster_delta = {own && !native_motion ? phase_u - turn.previous.u : 0.f,
                                own && !native_motion ? phase_v - turn.previous.v : 0.f},
               .prepared_feature = (ready_feature != nullptr ? ready_feature : &pending_feature),
               .prepared_source_generation = source.source_generation, .upscale_preset = turn.preset,
               .layer = turn.layers.Input()});
          turn.layers.exported = record.exported_layer;
          if (stream.output->preparation.AcknowledgeTransfer()) {
            stream.output->prepare_needed = false;
          }
          stream.status = record.status;
          if (record.status.reason != nullptr && std::string_view(record.status.reason) == "feature_preparation_pending") {
            stream.output->prepare_needed = true;
            const auto preparation = stream.output->preparation.Read();
            if (preparation.result != native_dlaa::Result::READY) stream.status = preparation;
          }
          stream.experimental_jitter = record.experimental_zero_jitter;
          turn.recorded = record.recorded_rgb;
          return record.needs_resolution;
        },
        .settle = +[](void* context, bool executed, ID3D12Fence* fence, uint64_t value) noexcept {
          auto& turn = *static_cast<EditTurn*>(context);
          auto& stream = *turn.stream;
          if (executed) {
            const bool proof = stream.output->edit.Commit(turn.id, fence, value);
            stream.output->unproven_submission = !proof;
            stream.written = proof && turn.recorded;
            if (stream.written && turn.layers.exported) {
              turn.layer_fence = fence;
              turn.layer_value = value;
            }
          } else {
            const auto discarded = stream.output->edit.Discard(turn.id);
            if (discarded.result == native_dlaa::Result::RELEASE_FAILED) {
              stream.status = discarded;
              stream.output->report_release_failure(discarded);
              return;
            }
          }
          if (turn.recorded && !stream.written) {
            stream.status = {.result = native_dlaa::Result::FAILED, .reason = "color_submission_unconfirmed"};
          }
        }};
  }
  const auto record_dlaa = [&] {
    edit_turn.layers.Deliver(stream, edit_turn.layer_fence.Get(), edit_turn.layer_value);
    if (raster_target.depth) {
      PlanSceneRaster(stream, queue, static_cast<HWND>(swapchain->get_hwnd()),
                      {frame.visible_width, frame.visible_height, frame.visible_width, frame.visible_height},
                      std::move(raster_target), edit_turn.game_jitter);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    ++stream.present_work.written;
#endif
    const auto& delivery = stream.standalone_guides;
    if (!delivery.HasGuides(frame.source_generation, frame.source_sequence)) return;
    stream.prepared_dlaa_amd_analysis = delivery.amd_analysis;
    const auto& output = stream.application_output;
    scene_feed::Record(output, output.generation, stream.application_sequence, scene_feed::Consumer::SR,
                       StandaloneMotionSource(delivery), StandaloneDepthSource(delivery));
  };
  const auto submit = [&]() {
    const InjectedCommandScope injected;
    if (before_nr) {
      // This is the admitted owner's graphics queue, ahead of any first
      // Evaluate. CPU recording completed on the worker, never here.
      stream.dlaa.output->preparation.Submit(native_queue);
    }
    temporal_backend::client::GuideSubmission::ReadPoint read_point;
    bool snapshot_for_xefg = false;
    std::shared_ptr<ID3D12Resource> confirmed_scene_depth;
    if (virtual_view && early_guides) {
      const auto& facts = stream.temporal_xefg_ui;
      const auto rate = RequestedStandaloneXeFGSettings(false, facts && facts->initial_rate ? &*facts->initial_rate : nullptr);
      snapshot_for_xefg = rate.interpolations >= 2
          && rate.interpolations <= temporal_backend::standalone_xefg::compatibility::MAX_INTERPOLATIONS;
    }
    SceneDepthTurn12 depth_turn;
    if (!depth_supplied && !carrier_depth && frame.native_depth && observed_depth
        && (!observed_depth.Current() || !depth_turn.Acquire(observed_depth))) {
      frame.native_depth = nullptr;
      frame.native_depth_inverted = true;
    }
    if (!depth_supplied && !carrier_depth && frame.native_depth && observed_depth) {
      if (observed_depth.source.frame != temporal_backend::standalone_xefg_camera::FrameId{
              frame.source_generation, frame.source_sequence}
          || observed_depth.Input() != frame.native_depth) return false;
      confirmed_scene_depth = observed_depth.Retain();
      depth_turn.BindDepth(stream, frame, shader_read_states);
    }
    // Preserve motion history for the estimator. Only the DLAA edit needs
    // to forget its prior depth convention when switching to/from a plane.
    const bool ordinary_input = stream.ordinary_depth_owner && confirmed_scene_depth;
    if (ordinary_input) stream.ordinary_depth_read_pending = true;
    if (before_nr) {
      edit_turn.ordinary_depth = ordinary_input;
      edit_turn.reset_ordinary_depth = ordinary_input != stream.dlaa_used_ordinary_depth;
    }
    if (game_guides) {
      const bool submitted = stream.standalone_submission.EditSubmitted(native_queue, frame, stream.standalone_guides, edit);
      if (submitted && stream.dlaa.written) {
        stream.dlaa_used_ordinary_depth = false;
        record_dlaa();
      }
      return submitted;
    }
    const bool read_capture = sr_fields12.Any();
    if (read_capture && private_guides && !OrderStandaloneDx12GuideRead(*native_guides, native_queue)) return false;
    const bool local_motion = !edited_scene && !carrier_bound
        && depth_turn.BindVelocity(stream, native_queue, frame, shader_read_states, need_motion);
    const bool local_depth_pair = shader_read_states.candidates.views.other_depth.resource != nullptr;
    const auto* reconstructed = confirmed_scene_depth && need_motion && stream.scene_camera_motion12
        ? &*stream.scene_camera_motion12 : stream.carrier_depth12.Motion(carrier_depth && !have.motion && !force_flow);
    if (video_guides && !fg_requested && !native_only && !native_guides && !dlaa_requested
        && !local_motion && !local_depth_pair && !reconstructed && sr::video::passes_before.load() == 0
        && stream.standalone_submission.TryStage(native_queue, frame,
            {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.standalone_guides,
            nullptr, 0, RequestedTemporalNvof(), RequestedAmdAnalysisSettings(), RequestedTemporalDepthPolicy())) return true;
    const bool supplied_motion = sl_tags && frame.native_motion
        && (!frame.motion_includes_jitter || frame.native_jitter_known);
    const bool raw_tags = sl_tags && sl_tags->BindStates(shader_read_states, frame.native_motion, frame.native_depth);
    const bool submitted = stream.standalone_submission.Submit(native_queue, frame,
        {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.standalone_guides,
        nullptr, 0, nullptr, supplied_motion ? temporal_backend::NvofOptionDx12{} : RequestedTemporalNvof(),
        (xefg && !virtual_view && !stream.temporal_media_source.associated ? &kStandaloneCameraShader : nullptr),
        (before_nr ? &edit : nullptr), RequestedAmdAnalysisSettings(), &kStandaloneSdkDepthShader, &read_point,
        false, false, RequestedTemporalDepthPolicy(), snapshot_for_xefg, false, native_only || edited_scene || depth_only,
        carrier_bound || raw_tags || local_motion || shader_read_states.candidates.views.depth.resource || ((native_only || edited_scene || depth_only) && guide_turn) ? &shader_read_states : nullptr,
        nullptr, false, confirmed_scene_depth, video_nr, reconstructed,
        (read_capture ? native_guides->DiscoveredInputs12(frame) : temporal_backend::client::DiscoveredSr12{}),
        stream.CompositionSource(confirmed_scene_depth ? observed_depth.source.generation : 0),
        confirmed_scene_depth ? observed_depth.CompositionFlags() : 0u);
    depth_turn.Release();
    if (sl_tags && read_point) {
      FinishApplicationTagsDx12(*sl_tags, frame, read_capture && !have.Any() ? native_guides : nullptr,
                                depth_supplied, stream.application_output, read_point,
                                submitted ? &stream.standalone_guides : nullptr);
      if (submitted && !have.Any() && !native_guides && frame.native_motion && depth_supplied
          && (!sl_tags->depth_copy || (read_point.copied_depth
              && stream.standalone_guides.native_depth_source == sl_tags->depth.identity))
          && sl_tags->parameters && sl_tags->jitter_known) {
        stream.standalone_guides.StampNativePair(sl_tags->motion_revision, sl_tags->motion.identity,
            sl_tags->depth.identity, stream.temporal_epoch, sequence,
            {sl_tags->parameters->jitter_x, sl_tags->parameters->jitter_y});
      }
    }
    if (read_capture && read_point) {
      native_guides->standalone_readers.emplace_back(std::move(read_point.fence), read_point.value);
    }
    if (submitted && confirmed_scene_depth) {
      if (ordinary_input) {
        stream.PublishOrdinaryDepth12(stream.standalone_guides);
      } else {
        stream.AttributeSceneDepth12(stream.standalone_guides);
      }
    }
    if (submitted && read_capture && read_point.value) {
      if (sr_fields12.motion && stream.standalone_guides.HasGameMotion()) {
        stream.standalone_guides.native_motion_source = native_guides->native_motion_source;
      }
      if (sr_fields12.depth) stream.standalone_guides.native_depth_source = native_guides->native_depth_source;
      if (private_guides != nullptr) {
        stream.standalone_dx12_guides = {.frame = {stream.temporal_epoch, sequence}, .read = native_guides->dx12_guide_read};
      }
      if (sr_fields12.motion && sr_fields12.depth && frame.native_jitter_known && native_guides->dx12_full_sr_output) {
        stream.standalone_guides.StampNativePair(native_guides->serial, native_guides->native_motion_source,
            native_guides->native_depth_source, stream.temporal_epoch, sequence,
            {native_guides->contract.jitter_x, native_guides->contract.jitter_y});
      }
      PublishStandaloneStreamlineCamera(stream, explicit_camera, stream.standalone_guides, native_guides,
                                       stream.temporal_epoch, sequence);
    }
    if (submitted) {
      // Record the SR fields after attributing an observed depth lease.
      if (before_nr && stream.dlaa.written) {
        stream.dlaa_used_ordinary_depth = ordinary_input;
        if (ordinary_input && stream.standalone_guides.discovered_depth) stream.ordinary_depth_delivered = true;
        record_dlaa();
      }
      ObserveStandaloneGuides(stream);
    }
    return submitted;
  };
  if (!before_nr) {
    if (early_guides) {
      queue->flush_immediate_command_list();
      fg::xefg::WithOrdinaryPresentCommit(owner->second.event_access, submit);
    } else {
      submit();
    }
    return;
  }
  if (owner == ordinary_present_attempts.end()) return;
  // Drain code already recorded through the host before this source read.
  queue->flush_immediate_command_list();
  if (!bridged) {
    if (!fg::xefg::WithOrdinaryPresentCommit(owner->second.event_access, submit)
        && stream.dlaa.status.result == native_dlaa::Result::READY) {
      stream.dlaa.status = {.result = native_dlaa::Result::BUSY, .reason = "current_color_submission_unconfirmed"};
    }
    return;
  }
  const auto& access = owner->second.event_access;
  if (fg::xefg::QueryOrdinaryPresent(access.swapchain, access.backbuffer, access.output) != access) return;
  const auto completed = bridge.fence_done12->GetCompletedValue();
  if (completed == UINT64_MAX || completed < bridge_pending_delivery_value) return;
  const InjectedCommandScope injected;
  auto& dlaa = stream.dlaa;
  dlaa.output->preparation.Submit(bridge.queue);
  auto composition = stream.CompositionSource();
  uint32_t composition_flags = 0;
  const auto submit_bridge = [&](const temporal_backend::client::GuideSubmission::NativeStates* states = nullptr) {
    return dlaa.output->bridge_dx11.Submit(
      {.bridge = {.context = bridge.context11, .queue = bridge.queue, .input11 = bridge.fence_in11,
                  .input12 = bridge.fence_in12, .done11 = bridge.fence_done11, .done12 = bridge.fence_done12,
                  .value = bridge_submitted_value.load(std::memory_order_relaxed) + 1},
       .application_color = color11,
       .same_device = +[](ID3D11Device* context_device, ID3D11Device* color_device) noexcept {
         return renodx::utils::directx::SameNativeObject(context_device, color_device);
       },
       .frame = frame,
       .guides_shader = {.data = __temporal_guides.data(), .size = __temporal_guides.size()},
       .nvof = RequestedTemporalNvof(), .amd_settings = RequestedAmdAnalysisSettings(),
       .submission = &stream.standalone_submission, .delivery = &stream.standalone_guides,
       .edit = &edit, .edit_committed = &dlaa.written, .depth_policy = RequestedTemporalDepthPolicy(), .native_only = native_only,
       .composition = composition, .composition_flags = composition_flags, .native_states = states},
      CreateSharedTwin,
      [&](auto&& deliver) { return fg::xefg::WithOrdinaryPresentCommit(access, deliver); });
  };
  native_dlaa::BridgeResultDx11 result;
  const auto* captured = SelectDlaaGuides(stream, color11, NativeIdentity(dx11), true);
  ApplyOrderedDx11Reset(stream, captured, frame);
  if (!ReadStandaloneFieldsDx11(&stream, &frame, captured, StandaloneSceneFieldsDx11(stream), true,
          PreferEstimatedMotion(), [&](const auto* states) {
            result = submit_bridge(states);
            return result.guides_submitted;
          }, {}, &composition, &composition_flags)) {
    result = submit_bridge();
    if (result.guides_submitted) {
      ObserveStandaloneGuides(stream);
    }
  }
  const bool performed_sdk_edit = dlaa.written;
  dlaa.written = result.written;
  if (result.written) {
    record_dlaa();
  }
  if (result.written || !result.guides_submitted || performed_sdk_edit) {
    dlaa.status = result.status;
  }
  if (result.consumed_value != 0) {
    bridge_submitted_value.store(result.consumed_value, std::memory_order_release);
    if (!result.done_queued) {
      bridge_pending_delivery_value = result.consumed_value;
      MarkBridgeLost("the Direct3D 12 DLAA transfer has no completion signal");
    }
  }
  if (performed_sdk_edit && !result.written) {
    dlaa.output->edit.Reset();
  }
}

inline void OnDx11PresentColor(
    reshade::api::command_queue* queue,
    reshade::api::swapchain* swapchain,
    const reshade::api::rect* source, const reshade::api::rect* destination,
    uint32_t dirty_rect_count, const reshade::api::rect*) {
  const auto found = std::ranges::find_if(dx11_present_color_turns.rbegin(), dx11_present_color_turns.rend(),
      [queue, swapchain](const Dx11PresentColorTurn& turn) { return turn.queue == queue && turn.swapchain == swapchain; });
  if (found == dx11_present_color_turns.rend()) return;
  const auto turn = *found;
  dx11_present_color_turns.erase(std::next(found).base());
  if (!temporal_callbacks_active.load(std::memory_order_acquire)
      || shutting_down.load(std::memory_order_acquire)) return;

  Dx11PreEffectsFallback fallback;
  GuardHook([&] {
    ObserveTemporalApplication(queue, swapchain, turn.application_started_ns, &fallback,
                               IsFullDx11PreEffectsEvent(source, destination, dirty_rect_count));
  });
  GuardHook([&] {
    RecordStandaloneD3DSource(queue, swapchain, StandaloneSourceTurn::BEFORE_NR);
    RunPresentPath(queue, swapchain, turn.auto_fallback, OrdinaryPresentColorTurn::AFTER_PRODUCERS, nullptr, &fallback);
    if (!fallback.Needed(nullptr)) return;
    {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(swapchain);
      if (stream == present_streams.end()) return;
      const auto& frame = stream->second;
      if (frame.temporal_frontend != reinterpret_cast<uintptr_t>(fallback.frontend)
          || frame.temporal_epoch != fallback.generation
          || frame.temporal_source.pair.current.source.sequence != fallback.sequence
          || frame.temporal_delivery.edited
          || !fallback.Needed(&frame.temporal_delivery)
          || frame.standalone_guides.HasReadyGuides(fallback.generation, fallback.sequence)) return;
    }
    // A deferred color turn still needs its original guide source now.
    // This is the last point before ReShade effects can change the image.
    const InjectedCommandScope injected;
    fallback.Capture();
  });
  if (PresentHookServes()) {
    last_present_steady_ns.store(SteadyNowNs(), std::memory_order_relaxed);
  }
}

inline void BindTemporalWindowBase(PresentStream* stream, temporal_backend::WindowFrameDx12* frame) {
  frame->source_epoch = stream->temporal_epoch;
  frame->source_sequence = stream->temporal_source.pair.current.source.sequence;
  frame->color_version = ++stream->temporal_color_version;
  frame->nr_edited = stream->temporal_delivery.edited;
}

inline bool FillTemporalWindowFrame(
    PresentStream* stream, const temporal_backend::client::Delivery& delivery, temporal_backend::WindowFrameDx12* frame,
    bool standalone_xefg = false, bool independent_fsr = false) {
  const auto& pair = stream->temporal_source.pair;
  const auto sequence = pair.current.source.sequence;
  const bool guides_current = delivery.HasGuides(stream->temporal_epoch, sequence);
  const bool observed_media = stream->temporal_media_source.associated && !stream->temporal_media_source.metadata.public_pts;
  if (!guides_current && !observed_media) return false;
  if (!standalone_xefg) BindTemporalWindowBase(stream, frame);
  frame->media = {.identified = stream->temporal_media_source.associated,
                  .observed_timing = observed_media,
                  .base_due_qpc = stream->temporal_media_due.base_due_qpc,
                  .clock = stream->temporal_media_due.clock};
  frame->discontinuity = !pair.continuous || stream->temporal_game_reset || delivery.reset;
  const auto current = pair.current.time.Seconds();
  if (current) {
    frame->source_time_ns = static_cast<int64_t>(*current * 1'000'000'000.L);
  }
  if (standalone_xefg) {
    frame->frame_time_ms = temporal_guides::SourceIntervalMs(pair);
  } else {
    frame->frame_time_ms = stream->application_interval_ms;
    if (const auto duration = stream->temporal_media_source.metadata.duration_100ns;
        stream->temporal_media_source.associated && duration && *duration > 0) {
      frame->frame_time_ms = static_cast<float>(*duration) / 10'000.f;
    }
    if (const auto previous = pair.previous.time.Seconds(); pair.continuous && current && previous) {
      frame->frame_time_ms = static_cast<float>((*current - *previous) * 1000.L);
    }
  }
  const auto& guides = delivery.guides;
  if (guides_current && guides.motion_ready && (guides.depth_ready || independent_fsr)) {
    frame->motion = guides.motion;
    frame->depth = (guides.depth_ready ? guides.depth : nullptr);
    frame->motion_scale_x = static_cast<float>(guides.width);
    frame->motion_scale_y = static_cast<float>(guides.height);
    if (!standalone_xefg) {
      const auto& camera = scene_feed::GeneratorCamera(delivery.generator_camera);
      if (camera.vertical_fov > 0.f) frame->vertical_fov = camera.vertical_fov;
      const auto phase = temporal_backend::fsr_prepare::JitterPixels(delivery.raster_jitter_uv, guides.width, guides.height);
      frame->jitter_x = phase[0];
      frame->jitter_y = phase[1];
    }
    frame->enabled = standalone_xefg || frame->frame_time_ms > 0.f;
  }
  return frame->enabled || observed_media;
}

// The two submissions may carry complementary fields for the same
// application. Keep a complete packet if it already owns both best fields.
inline void SelectStandaloneFgFields(temporal_backend::client::Delivery*& motion, temporal_backend::client::Delivery*& depth,
                                     temporal_backend::client::Delivery& other, uint64_t epoch, uint64_t sequence, bool force_flow) {
  using namespace temporal_backend;
  if (!motion->HasGuides(epoch, sequence) || !other.HasGuides(epoch, sequence)
      || !motion->context || !other.context || motion->context->device != other.context->device
      || motion->guides.width != other.guides.width || motion->guides.height != other.guides.height) return;
  const auto motion_rank = [force_flow](const client::Delivery& packet) {
    if (!packet.guides.motion_ready || !packet.guides.motion || packet.motion_source == MotionSourceDx12::UNAVAILABLE) return 0;
    if (packet.motion_source != MotionSourceDx12::NATIVE) return 1;
    if (force_flow) return 0;
    if (packet.reconstructed_motion) return 2;
    return packet.discovered_motion ? 3 : 4;
  };
  const auto depth_rank = [](const client::Delivery& packet) {
    if (!packet.guides.depth_ready || !packet.guides.depth) return 0;
    if (!packet.native_depth) return packet.depth_policy ? 1 : 0;
    return packet.discovered_depth ? 2 : 3;
  };
  const int m = motion_rank(other) - motion_rank(*motion);
  const int d = depth_rank(other) - depth_rank(*depth);
  if (m > 0 || (d > 0 && m == 0)) motion = &other;
  if (d > 0 || (m > 0 && d == 0)) depth = &other;
  if (motion != depth && motion->motion_tag && depth->depth_tag && motion->motion_tag->Conflicts(*depth->depth_tag)) {
    depth = motion;
  }
}

// Only the two selected fields are combined. The original submissions,
// their fences and the complete-pair receipts remain with their owners.
inline void BindStandaloneFgDepth(temporal_backend::client::Delivery& packet, const temporal_backend::client::Delivery& depth) {
  packet.guides.depth = depth.guides.depth;
  packet.guides.depth_ready = depth.guides.depth_ready;
  packet.native_depth = depth.native_depth;
  packet.native_depth_inverted = depth.native_depth_inverted;
  packet.native_depth_convention_known = depth.native_depth_convention_known;
  packet.native_depth_source = depth.native_depth_source;
  packet.depth_tag = depth.depth_tag;
  packet.depth_jitter_uv = depth.depth_jitter_uv;
  packet.UseDepthPhase();
  packet.discovered_depth = depth.discovered_depth;
  packet.discovered_sr_depth = depth.discovered_sr_depth;
  packet.carrier_depth = depth.carrier_depth;
  if (!packet.carrier_projection) packet.carrier_projection = depth.carrier_projection;
  if (!packet.generator_camera.Available()) packet.generator_camera = depth.generator_camera;
  packet.depth_binding = depth.depth_binding;
  packet.depth_policy = depth.depth_policy;
  // Each producer marks the fields it can deliver. A reader's history
  // reset still restarts interpolation when the other field is reused.
  packet.reset |= depth.reset;
  packet.xefg_snapshot.reset();
  packet.native_pair_capture = 0;
}

// FSR's window retains the color fence. Reuse an additional DX12 packet
// only when it is ordered on the same queue as the original guide reader.
inline bool SameFgGuideQueue12(const PresentStream& stream) {
  const auto* queue = stream.standalone_submission.queue.Get();
  if (!queue || stream.standalone_guides.fence.Get() != stream.standalone_submission.fence.Get()) return false;
  const auto* late = stream.temporal_delivery.fence.Get();
  return late && ((late == stream.temporal_nr_submission.fence.Get() && queue == stream.temporal_nr_submission.queue.Get())
      || (late == present_ring.fence && queue == present_ring.queue));
}

inline bool PrepareIndependentWindow(
    IDXGISwapChain4* chain, const temporal_backend::Dx11SourceFrame* bridge_frame, temporal_backend::WindowFrameDx12* frame,
    const temporal_dxgi::Dx12SourceFrame* source_frame = nullptr,
    temporal_backend::Dx11PrepareReceipt* prepare_receipt = nullptr) {
  if (!temporal_callbacks_active.load(std::memory_order_acquire)) return false;
  RuntimeLock lock(runtime_mutex);
  const auto entry = std::ranges::find_if(present_streams, [chain](const auto& item) {
    return item.second.temporal_frontend == reinterpret_cast<uintptr_t>(chain);
  });
  if (entry == present_streams.end()) {
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (UsesFrayxelGenerator(independent_fg_startup_engine.load(std::memory_order_acquire)) && trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "FrayxelFrontendNoOwner", TraceLoggingLevel(5),
          TraceLoggingPointer(chain, "Frontend"), TraceLoggingBool(bridge_frame != nullptr, "DX11"),
          TraceLoggingUInt64(present_streams.size(), "RegisteredStreams"));
    }
#endif
    return false;
  }
  auto& stream = entry->second;
  stream.prepared_fg_motion = {};
  if (stream.game_input_probe.BlocksPrepare(SteadyNowNs())) return false;
  // Only video frontends have the v6 tail. The submitted frame owns this
  // receipt even when no motion estimate was produced for the attempt.
  const auto* video_edit = !stream.temporal_video_input.width ? nullptr
      : source_frame ? &source_frame->video_edit : bridge_frame ? &bridge_frame->video_edit : nullptr;
  const auto apply_video_edit = [&] {
    if (!video_edit) return;
    stream.temporal_delivery.edited = frame->nr_edited = video_edit->nr_edited;
    stream.temporal_delivery.nr_workload = video_edit->nr_workload;
    frame->discontinuity |= video_edit->reset;
  };
  const bool frayxel = stream.temporal_fg_ui.installed_engine == ui::independent_fg_panel::Engine::NVIDIA_DLSS_MFG
      && stream.temporal_fg_ui.dlss && stream.temporal_fg_ui.dlss->model == ui::independent_fg_panel::kDlssMfgFrayxelModel;
  const bool game_input = fg::input::route.ForFrontend(stream.temporal_frontend) != fg::input::Source::NEXUS;
  const bool frayxel_application = frayxel && !game_input;
  // These producers read the full closed application image, not the guide
  // source's earlier scene. Use the existing color receipt keyed to the
  // actual frontend buffer/Present attempt for both.
  if (WriterUsesVfg(stream.temporal_fg_ui) || frayxel_application) {
    if (prepare_receipt != nullptr) prepare_receipt->pre_effects_not_read = true;
    const auto engine = static_cast<uint32_t>(*stream.temporal_fg_ui.installed_engine);
    if (!IndependentFgEnabledForEngine(engine)
        || OtherFgOwnsTemporalOutput(stream.application_output)) return false;
    auto source = stream.temporal_vfg_source;
    const auto matches_closed_color = [&](const auto& candidate, const ID3D12Resource* closed_color) {
      source.complete_scene = closed_color != nullptr && candidate.producer_fence != nullptr
          && candidate.producer_value != 0 && candidate.producer_fence->GetCompletedValue() != UINT64_MAX;
      return source.Matches(reinterpret_cast<uintptr_t>(candidate.application),
          reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(candidate.application_color)),
          candidate.buffer_generation, candidate.application_attempt, source.source_epoch, source.source_sequence);
    };
    const bool matches = (source_frame != nullptr ? matches_closed_color(*source_frame, source_frame->closed_color)
        : bridge_frame != nullptr && matches_closed_color(*bridge_frame, bridge_frame->shared_color));
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (frayxel_application && trace::Enabled()) {
      const auto emit = [&](const auto& candidate, ID3D12Resource* closed) {
        TraceLoggingWrite(trace::Provider(), "FrayxelFrontendInput", TraceLoggingLevel(5),
            TraceLoggingBool(matches, "Matched"), TraceLoggingBool(bridge_frame != nullptr, "DX11"),
            TraceLoggingUInt64(source.frontend, "ObservedFrontend"), TraceLoggingPointer(candidate.application, "Frontend"),
            TraceLoggingUInt64(source.application_color, "ObservedColor"),
            TraceLoggingPointer(renodx::utils::directx::NativeIdentity(candidate.application_color), "ApplicationColor"),
            TraceLoggingUInt64(source.buffer_generation, "ObservedGeneration"), TraceLoggingUInt64(candidate.buffer_generation, "Generation"),
            TraceLoggingUInt64(source.application_attempt, "ObservedAttempt"), TraceLoggingUInt64(candidate.application_attempt, "Attempt"),
            TraceLoggingUInt64(source.source_epoch, "Epoch"), TraceLoggingUInt64(source.source_sequence, "Sequence"),
            TraceLoggingBool(source.complete_scene, "Closed"), TraceLoggingPointer(closed, "ClosedColor"),
            TraceLoggingPointer(candidate.producer_fence, "ProducerFence"), TraceLoggingUInt64(candidate.producer_value, "ProducerValue"));
      };
      if (source_frame) { emit(*source_frame, source_frame->closed_color); }
      else if (bridge_frame) { emit(*bridge_frame, bridge_frame->shared_color); }
    }
#endif
    if (!matches) return false;
    frame->color_version = source.application_attempt;
    frame->source_time_ns = stream.application_time_ns;
    frame->frame_time_ms = stream.application_interval_ms;
    frame->discontinuity = stream.temporal_game_reset || (!game_input && stream.carrier_depth12.Reset());
    frame->nr_edited = stream.temporal_delivery.edited;
    apply_video_edit();
    const auto& media = stream.temporal_media_source;
    const auto& pair = stream.temporal_source.pair;
    frame->media = {.identified = media.associated || stream.temporal_source_pending};
    if (frame->media.identified) {
      frame->source_time_ns = 0;
      frame->frame_time_ms = 0.f;
      source.source_epoch = 0;
      source.source_sequence = 0;
      if (media.associated && pair.current.source.sequence == media.frame.source.sequence
          && temporal_guides::SameSequence(pair.current, media.frame)) {
        source.source_epoch = stream.temporal_epoch;
        source.source_sequence = media.frame.source.sequence;
        frame->discontinuity |= stream.temporal_source_new && !pair.continuous;
        frame->media.observed_timing = !media.metadata.public_pts;
        if (const auto pts = media.frame.time.Seconds(); media.metadata.public_pts
            && media.frame.time.kind == temporal_guides::ClockKind::MEDIA_PTS && pts && pts == pair.current.time.Seconds()) {
          const auto pts_ns = *pts * 1'000'000'000.L;
          if (pts_ns >= INT64_MIN && pts_ns < static_cast<long double>(INT64_MAX)) {
            frame->source_time_ns = static_cast<int64_t>(pts_ns);
            frame->frame_time_ms = temporal_guides::SourceIntervalMs(pair);
            frame->media.base_due_qpc = stream.temporal_media_due.base_due_qpc;
            frame->media.clock = stream.temporal_media_due.clock;
          }
        }
      } else {
        frame->discontinuity = true;
      }
    } else if (stream.temporal_source_new && pair.previous.content == temporal_guides::Content::MEDIA) {
      frame->discontinuity = true;
    }
    frame->source_epoch = source.source_epoch;
    frame->source_sequence = source.source_sequence;
    stream.temporal_vfg_source.source_epoch = source.source_epoch;
    stream.temporal_vfg_source.source_sequence = source.source_sequence;
    if (engine == kNvidiaVfgEngine && frame->nr_edited && independent_vfg_dynamic.load(std::memory_order_relaxed) != 0) {
      // This receipt comes from the NR write in this same application turn,
      // rather than a requested resolution or the last UI sample.
      const temporal_backend::VfgNrWorkloadDxgi size{frame->source_epoch, frame->source_sequence,
                                                     frame->color_version, stream.temporal_delivery.nr_workload};
      chain->SetPrivateData(temporal_backend::NVIDIA_VFG_NR_WORKLOAD_DXGI, sizeof(size), &size);
    }
    frame->enabled = true;
    return true;
  }
  if (frayxel) {
    if (!IndependentFgEnabledForEngine(kDlssMfgEngine) || OtherFgOwnsTemporalOutput(stream.application_output)
        || stream.temporal_source_pending || !temporal_guides::Known(stream.temporal_source.pair.current)
        || !frame->complete_base) return false;
    const auto& pair = stream.temporal_source.pair;
    const auto match = [&](const auto* source, ID3D12Resource* closed_color) {
      if (!source || !closed_color || !source->producer_fence || !source->producer_value
          || source->producer_fence->GetCompletedValue() == UINT64_MAX) return false;
      auto identity = stream.standalone_source;
      identity.complete_scene = true; // The frontend closed and fenced this actual full base.
      return identity.Matches(reinterpret_cast<uintptr_t>(source->application),
          reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(source->application_color)),
          source->buffer_generation, source->application_attempt, stream.temporal_epoch, pair.current.source.sequence);
    };
    if ((source_frame ? !match(source_frame, source_frame->closed_color)
                       : !bridge_frame || !match(bridge_frame, bridge_frame->shared_color))
        || (game_input
            && !stream.native_input.Matches(stream.temporal_frontend, stream.temporal_epoch, pair.current.source.sequence))) return false;
    if (prepare_receipt) { prepare_receipt->pre_effects_not_read = true; }
    BindTemporalWindowBase(&stream, frame);
    frame->source_time_ns = stream.application_time_ns;
    frame->frame_time_ms = stream.application_interval_ms;
    frame->discontinuity = stream.temporal_game_reset || !pair.continuous || (!game_input && stream.carrier_depth12.Reset());
    frame->media.identified = stream.temporal_media_source.associated;
    apply_video_edit();
    frame->enabled = true;
    return true;
  }
  if (!EffectiveIndependentFgEnabled()) return false;
  const auto& pair = stream.temporal_source.pair;
  if (stream.temporal_source_pending || !temporal_guides::Known(pair.current)) return false;
  const auto sequence = pair.current.source.sequence;
  const bool standalone_xefg = reinterpret_cast<uintptr_t>(chain) == standalone_xefg_frontend.load(std::memory_order_acquire);
  const auto matches = [&](const auto* source) {
    return source != nullptr && stream.standalone_source.Matches(reinterpret_cast<uintptr_t>(source->application),
        reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(source->application_color)),
        source->buffer_generation, source->application_attempt, stream.temporal_epoch, sequence);
  };
  if (standalone_xefg) {
    if (bridge_frame != nullptr ? !matches(bridge_frame) : !matches(source_frame)) return false;
    // The relay also presents B during warm-up and on missing guides. Keep
    // that same application's identity across both outcomes of Prepare.
    BindTemporalWindowBase(&stream, frame);
  }
  const auto& private_guides = stream.standalone_dx12_guides;
  if (source_frame != nullptr && private_guides.read != nullptr
      && private_guides.frame == temporal_backend::standalone_xefg_camera::FrameId{stream.temporal_epoch, sequence}) {
    const auto capture = std::ranges::find(present_guide_sets, private_guides.read->capture_serial, &PresentGuideSet::serial);
    if ((!standalone_xefg && !matches(source_frame)) || capture == std::end(present_guide_sets) || capture->dx12_guide_read != private_guides.read
        || source_frame->producer_fence == nullptr || source_frame->producer_value == 0
        || source_frame->producer_fence->GetCompletedValue() == UINT64_MAX
        || !MatchesStandaloneDx12GuideRead(*capture, stream, private_guides.read->present_queue.Get(), source_frame->application_color)
        || StandaloneDx12GuideSubmission(*capture).second == 0) return false;
  }
  if (standalone_xefg) {
    if (bridge_frame != nullptr && frame->complete_base != nullptr
        && frame->complete_base != bridge_frame->shared_color
        && frame->producer_fence == bridge_frame->producer_fence
        && frame->producer_value == bridge_frame->producer_value) {
      // A prefilled buffer already has the bridge queue's copy ahead of its
      // consumer. The managed FG receiver imports the shared source itself.
      frame->producer_fence = nullptr;
      frame->producer_value = 0;
    }
    const auto& camera = stream.standalone_explicit_camera;
    if (source_frame != nullptr && camera.dx12_capture_serial != 0
        && camera.frame == temporal_backend::standalone_xefg_camera::FrameId{stream.temporal_epoch, sequence}) {
      const auto capture = std::ranges::find(present_guide_sets, camera.dx12_capture_serial, &PresentGuideSet::serial);
      if (capture == std::end(present_guide_sets) || StandaloneDx12GuideSubmission(*capture).second == 0) return false;
    }
  }
  const auto& early = stream.standalone_dx11_early;
  bool early_source_matches = false;
  if (bridge_frame != nullptr && early.source_epoch == stream.temporal_epoch && early.source_sequence == sequence) {
    const auto application_color = reinterpret_cast<uintptr_t>(
        renodx::utils::directx::NativeIdentity(bridge_frame->application_color));
    if (application_color == 0 || early.application_color != application_color
        || early.buffer_generation != bridge_frame->buffer_generation
        || early.application_attempt != bridge_frame->application_attempt
        || early.color != bridge_frame->pre_effects_color
        || early.producer_fence != bridge_frame->pre_effects_fence
        || early.producer_value != bridge_frame->pre_effects_value
        || !stream.standalone_guides.HasGuides(stream.temporal_epoch, sequence)) {
      // The early guide belongs to a different front-end recording. Do not
      // accept it or start the same input again on that estimation history.
      // The submission slot still owns the recorded resources until retirement.
      stream.standalone_guides = {};
      return false;
    }
    early_source_matches = true;
  }
  auto* delivery = &stream.temporal_delivery;
  const auto& early_delivery = stream.standalone_guides;
  const bool prefer_early_native = early_source_matches
      && early_delivery.HasGuides(stream.temporal_epoch, sequence)
      && (early_delivery.HasNativeMotion() || early_delivery.native_depth)
      && !delivery->HasNativeMotion() && !delivery->native_depth;
  const auto& explicit_delivery = stream.standalone_explicit_camera;
  const bool explicit_late_camera = explicit_delivery.camera && explicit_delivery.camera->confirmed
      && explicit_delivery.frame == temporal_backend::standalone_xefg_camera::FrameId{stream.temporal_epoch, sequence}
      && explicit_delivery.fence == delivery->fence.Get() && explicit_delivery.value == delivery->value;
  const bool equivalent_early_native = standalone_xefg && early_source_matches && !explicit_late_camera
      && early_delivery.HasGuides(stream.temporal_epoch, sequence)
      && delivery->HasGuides(stream.temporal_epoch, sequence)
      && early_delivery.HasGameMotion() && delivery->HasGameMotion()
      && early_delivery.native_depth && delivery->native_depth
      && early_delivery.native_depth_inverted == delivery->native_depth_inverted
      && early_delivery.native_pair_capture != 0
      && early_delivery.native_pair_capture == delivery->native_pair_capture
      && early_delivery.native_motion_source != 0
      && early_delivery.native_motion_source == delivery->native_motion_source
      && early_delivery.native_depth_source != 0
      && early_delivery.native_depth_source == delivery->native_depth_source
      && early_delivery.guides.motion != nullptr && early_delivery.guides.motion_ready
      && early_delivery.guides.depth != nullptr && early_delivery.guides.depth_ready
      && early_delivery.guides.width == delivery->guides.width
      && early_delivery.guides.height == delivery->guides.height
      && early_delivery.reset == delivery->reset;
  // NR retains its own delivery. XeFG must not replace an exact earlier
  // native pair with the later equivalent just before its camera read.
  if (game_input && (!matches(source_frame)
      || !stream.native_input.Matches(stream.temporal_frontend, stream.temporal_epoch, sequence))) return false;
  // Reuse the original scene's estimate, or let the existing snapshot reader
  // produce it. NR may have estimated from color that already includes effects.
  const bool use_scene_estimate = bridge_frame != nullptr && bridge_frame->pre_effects_color != nullptr
      && video_edit == nullptr && !delivery->native_depth && !delivery->HasNativeMotion() && !delivery->reconstructed_motion;
  const bool force_flow = !game_input && PreferEstimatedMotion();
  if (game_input || use_scene_estimate || prefer_early_native || equivalent_early_native
      || (force_flow && (delivery->HasNativeMotion() || delivery->reconstructed_motion))
      || !delivery->HasGuides(stream.temporal_epoch, sequence)) {
    delivery = &stream.standalone_guides;
  }
  std::optional<temporal_backend::client::Delivery> flow;
  if (force_flow && delivery->HasGuides(stream.temporal_epoch, sequence)
      && (delivery->HasNativeMotion() || delivery->reconstructed_motion)) {
    flow = stream.standalone_submission.EstimatedMotion(*delivery);
    if (!flow) return false;
    delivery = &*flow;
  }
  const bool native_only = game_input || !TemporalGuideEstimationEnabled();
  if (game_input && !delivery->HasGuides(stream.temporal_epoch, sequence)) return false;
  if (!native_only && bridge_frame != nullptr && bridge_frame->pre_effects_color != nullptr
      && stream.temporal_source_new && !delivery->HasGuides(stream.temporal_epoch, sequence)) {
    // FG-only analysis reads the earlier scene snapshot, not the finished
    // color to be presented. The frontend keeps it until this queue read.
    early_source_matches = false;
    const InjectedCommandScope injected;
    const bool virtual_view = standalone_xefg && CanEstimateStandaloneFrame(
        stream, renodx::utils::directx::NativeIdentity(bridge.device11_base), true);
    stream.standalone_submission.Submit(bridge.queue, {.color = bridge_frame->pre_effects_color, .color_state = bridge_frame->pre_effects_state, .color_space = bridge_frame->pre_effects_color_space, .source_generation = stream.temporal_epoch, .source_sequence = sequence, .reset = !pair.continuous, .visible_x = pair.current.region.x, .visible_y = pair.current.region.y, .visible_width = pair.current.region.width, .visible_height = pair.current.region.height},
                                        {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, delivery,
                                        bridge_frame->pre_effects_fence, bridge_frame->pre_effects_value,
                                        nullptr, RequestedTemporalNvof(),
                                        (standalone_xefg && !virtual_view && !stream.temporal_media_source.associated
                                             ? &kStandaloneCameraShader : nullptr),
                                        nullptr, RequestedAmdAnalysisSettings(), &kStandaloneSdkDepthShader,
                                        nullptr, false, false, RequestedTemporalDepthPolicy(),
                                        false, false, false, nullptr, nullptr, false, {}, false, nullptr, {}, stream.CompositionSource());
  }
  auto* motion_owner = delivery;
  auto* depth_owner = delivery;
  std::optional<temporal_backend::client::Delivery> mixed;
  // XeFG carries both fences. DX11's private reads and FSR already
  // share the bridge queue, including the late NR recording.
  if (!game_input && !flow && (standalone_xefg || (bridge_frame ? matches(bridge_frame)
                                                               : matches(source_frame) && SameFgGuideQueue12(stream)))) {
    auto& other = (delivery == &stream.standalone_guides ? stream.temporal_delivery : stream.standalone_guides);
    SelectStandaloneFgFields(motion_owner, depth_owner, other, stream.temporal_epoch, sequence, force_flow);
    delivery = motion_owner;
    if (motion_owner != depth_owner) {
      delivery = &mixed.emplace(*motion_owner);
      BindStandaloneFgDepth(*delivery, *depth_owner);
    }
  }
  if (!TemporalGuideEstimationEnabled()
      && (delivery->motion_source != temporal_backend::MotionSourceDx12::NATIVE
          || !delivery->native_depth)) return false;
  const bool prepared = FillTemporalWindowFrame(&stream, *delivery, frame, standalone_xefg, !standalone_xefg);
  apply_video_edit();
  if (prepared && frame->enabled && !standalone_xefg) {
    const auto* producer = delivery->context.get();
    const auto& region = pair.current.region;
    if (producer != nullptr && frame->final_color != nullptr && frame->motion != nullptr
        && region.x < producer->width && region.y < producer->height
        && region.width <= producer->width - region.x && region.height <= producer->height - region.y) {
      const auto color = frame->final_color->GetDesc();
      const auto motion = frame->motion->GetDesc();
      // FSR's renderSize and motionVectorScale name the guide raster.
      // Only the generation rectangle follows the larger displayed base.
      const auto raster = stream.temporal_video_input;
      frame->enabled = (raster.width ? raster.width == producer->width && raster.height == producer->height
                                    : color.Width == producer->width && color.Height == producer->height)
          && motion.Width != 0 && motion.Height != 0
          && motion.Width <= color.Width && motion.Height <= color.Height
          && motion.Width == delivery->guides.width && motion.Height == delivery->guides.height;
      if (frame->enabled && frame->depth != nullptr) {
        const auto depth = frame->depth->GetDesc();
        const bool full_depth = region.width == producer->width && region.height == producer->height
            && depth.Width == motion.Width && depth.Height == motion.Height
            && depth.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && depth.DepthOrArraySize == 1
            && depth.SampleDesc.Count == 1 && (depth.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0;
        if (!full_depth) {
          if (native_only) return false;
          // The independent FSR owner supplies a plane over the full Prepare raster.
          frame->depth = nullptr;
        }
      }
    } else {
      frame->enabled = false;
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (standalone_xefg && prepared && frame->enabled && (bridge_frame != nullptr || source_frame != nullptr)
      && delivery->HasGuides(stream.temporal_epoch, sequence) && trace::Enabled()) {
    const bool native_motion = frame->motion != nullptr && frame->motion == delivery->guides.motion
        && delivery->HasGameMotion();
    const bool native_depth = frame->depth != nullptr && frame->depth == delivery->guides.depth && delivery->native_depth;
    const auto* found = scene_layers::Current(stream.discovered_layers, stream.temporal_epoch, sequence);
    const auto* adjusted = stream.SrLayers(stream.temporal_epoch, sequence);
    TraceLoggingWrite(trace::Provider(), "StandaloneXeFGGuideSource", TraceLoggingLevel(5),
        TraceLoggingUInt64(stream.temporal_epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
        TraceLoggingUInt64(frame->color_version, "ColorVersion"), TraceLoggingBool(bridge_frame != nullptr, "DX11Bridge"),
        TraceLoggingBool(native_motion, "NativeMotion"), TraceLoggingBool(native_depth, "NativeDepth"),
        TraceLoggingBool(delivery->context != nullptr && delivery->context->native_only, "NativeOnly"),
        TraceLoggingUInt64(delivery->guides.dispatched_sources, "EstimationAllowedSources"),
        TraceLoggingUInt64(delivery->native_pair_capture, "SrCapture"),
        TraceLoggingUInt64(delivery->native_motion_source, "SrMotion"),
        TraceLoggingUInt64(delivery->native_depth_source, "SrDepth"),
        TraceLoggingBool(delivery->native_depth_inverted, "SrInvertedDepth"),
        TraceLoggingBool(delivery->native_depth_convention_known, "DepthConventionKnown"),
        TraceLoggingBool(frame->nr_edited, "NrEdited"),
        TraceLoggingUInt64(stream.standalone_source.application_color, "ApplicationColor"),
        TraceLoggingUInt32(static_cast<uint32_t>(stream.temporal_application_color_space), "ApplicationColorSpace"),
        TraceLoggingBool(stream.layer_color_changed, "LayerColorChanged"),
        TraceLoggingUInt64(found ? reinterpret_cast<uintptr_t>(found->hudless.texture.Get()) : 0, "SceneHudless"),
        TraceLoggingUInt64(found ? reinterpret_cast<uintptr_t>(found->edited_hudless.texture.Get()) : 0, "SceneEditedHudless"),
        TraceLoggingUInt64(adjusted ? reinterpret_cast<uintptr_t>(adjusted->hudless.texture.Get()) : 0, "SrHudless"),
        TraceLoggingUInt64(adjusted ? reinterpret_cast<uintptr_t>(adjusted->edited_hudless.texture.Get()) : 0, "SrEditedHudless"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(frame->motion), "InputMotion"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(frame->depth), "InputDepth"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(delivery->fence.Get()), "GuideFence"),
        TraceLoggingUInt64(delivery->value, "GuideFenceValue"));
  }
  if (standalone_xefg && source_frame != nullptr && trace::Enabled()) {
    const bool motion_bound = prepared && frame->enabled && frame->motion != nullptr
        && frame->motion == delivery->guides.motion;
    const auto* read = (private_guides.frame == temporal_backend::standalone_xefg_camera::FrameId{stream.temporal_epoch, sequence}
        ? private_guides.read.get() : nullptr);
    const auto capture = std::ranges::find(present_guide_sets, read ? read->capture_serial : 0, &PresentGuideSet::serial);
    const bool associated = read && capture != std::end(present_guide_sets) && capture->dx12_ordered_sr_output
        && !capture->native_copy_tail.sealed;
    const auto* copy = associated ? [&]() -> const StandaloneSceneWrite* {
      uint64_t generation = 0;
      UINT bytes = sizeof(generation);
      if (!source_frame->application_color
          || FAILED(source_frame->application_color->GetPrivateData(kAdaptiveOutputIdentityGuid, &bytes, &generation))
          || bytes != sizeof(generation) || generation == 0) return nullptr;
      for (const auto& write : capture->dx12_ordered_writes) {
        if (write.resource == stream.standalone_source.application_color && write.resource_generation == generation
            && write.recording->submitted.load()) return &write;
      }
      return nullptr;
    }() : nullptr;
    TraceLoggingWrite(trace::Provider(), "StandaloneXeFGDx12Source", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame->application), "Frontend"),
        TraceLoggingUInt64(source_frame->buffer_generation, "BufferGeneration"),
        TraceLoggingUInt64(source_frame->application_attempt, "ApplicationAttempt"),
        TraceLoggingUInt64(stream.temporal_epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
        TraceLoggingUInt64(frame->color_version, "ColorVersion"),
        TraceLoggingUInt64(stream.standalone_source.application_color, "ApplicationColor"),
        TraceLoggingUInt64(read ? read->capture_serial : 0, "SrCapture"),
        TraceLoggingUInt64(read ? reinterpret_cast<uintptr_t>(read->motion.Get()) : 0, "SnapshotMotion"),
        TraceLoggingUInt64(read ? reinterpret_cast<uintptr_t>(read->depth.Get()) : 0, "SnapshotDepth"),
        TraceLoggingUInt64(read ? reinterpret_cast<uintptr_t>(read->producer_queue.Get()) : 0, "SrQueue"),
        TraceLoggingUInt64(read ? reinterpret_cast<uintptr_t>(read->present_queue.Get()) : 0, "PresentQueue"),
        TraceLoggingBool(read && read->game_waited.load(std::memory_order_acquire), "GameWaited"),
        TraceLoggingBool(read && read->private_ordered, "PrivateOrdered"),
        TraceLoggingBool(associated, "OrderedAssociation"),
        TraceLoggingBool(associated && !copy, "SingleViewSameQueue"),
        TraceLoggingBool(associated && copy && copy->copy_source != capture->sr_source.resource
            && capture->CrossQueueScene(*copy), "CrossQueueScene"),
        TraceLoggingBool(associated && copy && capture->dx12_sr_read.use != StandaloneSrRead::Use::COPY
            && capture->HasOrderedSrRead(*copy), "SrReadTransition"),
        TraceLoggingUInt64(read && capture != std::end(present_guide_sets) ? capture->sr_source.resource : 0, "SrOutput"),
        TraceLoggingUInt64(copy ? copy->copy_source : 0, "FinalCopySource"),
        TraceLoggingUInt64(copy ? copy->copy_source_generation : 0, "FinalCopyGeneration"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(frame->motion), "InputMotion"),
        TraceLoggingUInt32(motion_bound ? static_cast<uint32_t>(delivery->motion_source) : 0, "MotionSource"),
        TraceLoggingUInt64(motion_bound ? reinterpret_cast<uintptr_t>(delivery->fence.Get()) : 0, "GuideFence"),
        TraceLoggingUInt64(motion_bound ? delivery->value : 0, "GuideFenceValue"));
  }
  if (bridge_frame != nullptr && !standalone_xefg && stream.application_output && trace::Enabled()) {
    const auto& receipt = delivery->amd_analysis.refinement;
    const bool current = delivery->HasGuides(stream.temporal_epoch, sequence) && delivery->context != nullptr;
    const bool bound_motion = current && prepared && frame->enabled && frame->motion != nullptr
                              && frame->motion == delivery->guides.motion;
    // A warming product can explain a rejection even when it supplies no motion texture.
    const bool exact = current && delivery->context->native != nullptr
                       && delivery->motion_source == temporal_backend::MotionSourceDx12::AMD_ESTIMATED
                       && receipt.source_generation == stream.temporal_epoch && receipt.source_sequence == sequence;
    auto* const guide_queue = (delivery == &stream.temporal_delivery ? bridge.queue : stream.standalone_submission.queue.Get());
    TraceLoggingWrite(trace::Provider(), "AmdFlowDx11FsrBinding", TraceLoggingLevel(5),
        TraceLoggingUInt64(stream.application_output.swapchain, "Output"),
        TraceLoggingUInt64(stream.application_output.device, "OutputDevice"),
        TraceLoggingUInt64(stream.application_output.view, "OutputView"),
        TraceLoggingUInt64(stream.application_output.generation, "OutputGeneration"),
        TraceLoggingUInt64(stream.temporal_epoch, "SourceEpoch"),
        TraceLoggingUInt64(sequence, "SourceSequence"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(bridge_frame->application), "Frontend"),
        TraceLoggingUInt64(bridge_frame->buffer_generation, "Generation"),
        TraceLoggingUInt64(bridge_frame->application_attempt, "Attempt"),
        TraceLoggingUInt64(frame->color_version, "ColorVersion"),
        TraceLoggingUInt64(bound_motion ? reinterpret_cast<uintptr_t>(frame->motion) : 0, "Motion"),
        TraceLoggingUInt64(current && prepared && frame->enabled && frame->depth == delivery->guides.depth
            ? reinterpret_cast<uintptr_t>(frame->depth) : 0, "Depth"),
        TraceLoggingBool(current && prepared && frame->enabled && frame->depth != nullptr
            && frame->depth == delivery->guides.depth
            && delivery->depth_binding == temporal_backend::client::DepthBindingDx12::NATIVE, "NativeDepth"),
        TraceLoggingUInt64(current ? reinterpret_cast<uintptr_t>(guide_queue) : 0, "Queue"),
        TraceLoggingUInt64(current ? reinterpret_cast<uintptr_t>(delivery->fence.Get()) : 0, "GuideFence"),
        TraceLoggingUInt64(current ? delivery->value : 0, "GuideValue"),
        TraceLoggingUInt64(exact ? reinterpret_cast<uintptr_t>(delivery->context->native) : 0, "Producer"),
        TraceLoggingUInt64(exact ? receipt.product_id : 0, "Product"),
        TraceLoggingUInt32(bound_motion ? static_cast<uint32_t>(delivery->motion_source) : 0, "MotionSource"),
        TraceLoggingUInt32(exact ? static_cast<uint32_t>(receipt.requested) : 0, "Requested"),
        TraceLoggingUInt32(exact ? static_cast<uint32_t>(receipt.write_status) : 0, "WriteSeen"),
        TraceLoggingUInt32(exact ? static_cast<uint32_t>(receipt.fallback) : 0, "FallbackSeen"),
        TraceLoggingUInt32(exact ? receipt.grid.width : 0, "GridWidth"),
        TraceLoggingUInt32(exact ? receipt.grid.height : 0, "GridHeight"));
  }
#endif
  if (prepared && early_source_matches && prepare_receipt != nullptr) {
    prepare_receipt->pre_effects_not_read = true;
  }
  if (prepared && frame->enabled && frame->motion != nullptr
      && frame->motion == delivery->guides.motion
      && delivery->motion_source != temporal_backend::MotionSourceDx12::UNAVAILABLE) {
    stream.prepared_fg_motion = {
        .epoch = frame->source_epoch, .sequence = frame->source_sequence,
        .source = (delivery->reconstructed_motion ? std::nullopt : std::optional{delivery->motion_source}),
        .amd_analysis = delivery->amd_analysis, .application_sequence = stream.application_sequence,
        .scene_motion = StandaloneMotionSource(*delivery),
        .scene_depth = (frame->depth ? StandaloneDepthSource(*delivery) : scene_feed::Source::PLANE)};
    if (standalone_xefg && !game_input && !flow) {
      const auto owner = [&](const auto* packet) {
        return PresentStream::PreparedFgMotion::GuideOwner{packet->fence.Get(), packet->value, packet == &stream.standalone_guides};
      };
      stream.prepared_fg_motion.xefg_motion = owner(motion_owner);
      stream.prepared_fg_motion.xefg_depth = owner(depth_owner);
      stream.prepared_fg_motion.xefg_bridge = bridge_frame != nullptr;
    }
  }
  return prepared && (frame->enabled || frame->media.observed_timing);
}

inline bool SubmitOptiTemporalFrame(const fg::xefg::SourceTemporalAccess& access, UINT flags,
                                    const DXGI_PRESENT_PARAMETERS* parameters) noexcept {
  if (access.swapchain == nullptr || access.queue == nullptr || !access.output || access.source_owner == 0
      || (flags & DXGI_PRESENT_TEST) != 0 || !temporal_callbacks_active.load(std::memory_order_acquire)) {
    return false;
  }
  const auto retire = [&access]() noexcept {
    temporal_backend::opti_ffx::Retire(access);
    GuardHook([&] {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(reinterpret_cast<const void*>(access.source_owner));
      if (stream != present_streams.end() && stream->second.external_source_frame.sdk == access.Identity()
          && stream->second.temporal_external_input_owner == access.Identity()) {
        stream->second.temporal_external_input_ns = 0;
        stream->second.temporal_external_input_owner = {};
        stream->second.temporal_external_fg_motion = {};
        stream->second.temporal_fg_ui.external_input_submitted = false;
      }
    });
    return false;
  };
  if (!ExternalIndependentFgGuideFeedEnabled() || access.native_guides) return retire();
  if (parameters != nullptr
      && (parameters->DirtyRectsCount != 0 || parameters->pScrollRect != nullptr || parameters->pScrollOffset != nullptr)) {
    // The existing owner must close a partial image before it can be used
    // as this frame's full interpolation color.
    return retire();
  }
  try {
    Microsoft::WRL::ComPtr<IDXGISwapChain3> chain;
    Microsoft::WRL::ComPtr<ID3D12Resource> color;
    if (FAILED(access.swapchain->QueryInterface(IID_PPV_ARGS(&chain)))
        || FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color)))
        || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get())) != access.backbuffer) {
      return retire();
    }
    temporal_backend::WindowFrameDx12 frame{.final_color = color.Get(), .enabled = false};
    temporal_backend::client::Delivery retained;
    decltype(present_streams.begin()->second.external_source_frame) ticket;
    {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(reinterpret_cast<const void*>(access.source_owner));
      if (stream != present_streams.end() && stream->second.external_source_frame.Matches(access, stream->second.application_output, stream->second.application_sequence)
          && stream->second.temporal_provider_consumer && !stream->second.temporal_source_pending
          && temporal_guides::Known(stream->second.temporal_source.pair.current)) {
        auto& current = stream->second;
        // A DO_NOT_WAIT retry can enter the native hook without another
        // application/FX callback. A prepared frame may only be offered once.
        if (current.external_source_frame.consumed) return false;
        ticket = current.external_source_frame;
        if (output_framerate::ResolveRegisteredPresentOutput(ticket.application_registration) != ticket.application_output
            || current.temporal_source.pair.current.source.sequence != ticket.application_sequence) {
          return false;
        }
        const auto& source = current.temporal_source.pair.current;
        retained = (current.temporal_delivery.HasGuides(current.temporal_epoch, source.source.sequence)
                        ? current.temporal_delivery
                        : current.standalone_guides);
        // External supply still requires the producer's own full-raster depth and coverage receipt.
        const auto& region = source.region;
        const auto& producer = retained.context;
        const bool depth_matches_raster = !retained.depth_policy || retained.native_depth
            || (producer != nullptr && region.x == 0 && region.y == 0
                && region.width == producer->width && region.height == producer->height);
        if (FillTemporalWindowFrame(&current, retained, &frame) && frame.enabled
            && depth_matches_raster
            && retained.ReadDepthCoverage() == temporal_backend::DepthCoverage::FULL) {
          frame.color_space = (source.encoding == temporal_guides::Encoding::PQ      ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                               : source.encoding == temporal_guides::Encoding::SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                     : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
          frame.producer_fence = retained.fence.Get();
          frame.producer_value = retained.value;
          if (!current.external_source_frame.Consume()) return false;
          ticket = current.external_source_frame;
        } else {
          frame.enabled = false;
        }
      }
    }
    // Retire outside runtime_mutex; the SDK's Disable callback can revisit
    // the ordinary runtime while releasing its previous color and guides.
    if (!frame.enabled) return retire();
    const auto result = temporal_backend::opti_ffx::Submit(access, frame);
    if (result == temporal_backend::WindowResult::READY || result == temporal_backend::WindowResult::WARMING) {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(reinterpret_cast<const void*>(access.source_owner));
      if (stream != present_streams.end() && stream->second.external_source_frame == ticket
          && stream->second.temporal_epoch == frame.source_epoch
          && stream->second.temporal_source.pair.current.source.sequence == frame.source_sequence) {
        stream->second.temporal_external_input_ns = SteadyNowNs();
        stream->second.temporal_external_input_owner = access.Identity();
        const bool supplied_motion = frame.motion != nullptr && frame.motion == retained.guides.motion
            && retained.guides.motion_ready;
        stream->second.temporal_external_fg_motion = {
            .source = (supplied_motion && !retained.reconstructed_motion
                && retained.motion_source != temporal_backend::MotionSourceDx12::UNAVAILABLE
                ? std::optional{retained.motion_source} : std::nullopt),
            .observed_ns = stream->second.temporal_external_input_ns,
            .configuration = configuration_generation.load(),
            .amd_analysis = (supplied_motion ? retained.amd_analysis : temporal_backend::AmdAnalysisUse{})};
        stream->second.temporal_fg_ui.external_input_submitted = true;
        if (result == temporal_backend::WindowResult::READY && supplied_motion) {
          const auto& output = stream->second.application_output;
          scene_feed::Record(output, output.generation, ticket.application_sequence, scene_feed::Consumer::FG,
                             StandaloneMotionSource(retained), StandaloneDepthSource(retained));
        }
      }
      return true;
    }
  } catch (...) {
  }
  return retire();
}

// Read only under runtime_mutex, from the selected application's actual owner.
inline std::optional<temporal_backend::WindowResult> ReadIndependentDxgiStatus(
    const output_framerate::OutputIdentity& output, int64_t now) {
  if (!output || output.view != 0) return {};
  const auto entry = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
  if (entry == present_streams.end()) return {};
  const auto& stream = entry->second;
  if (stream.application_output != output || !stream.temporal_fg_owner || stream.temporal_fg_status_ns <= 0
      || now < stream.temporal_fg_status_ns
      || now - stream.temporal_fg_status_ns > gpu_timers::internal::kSampleAgeNs) return {};
  return stream.temporal_fg_status;
}

inline const char* IndependentFgStatusText(temporal_backend::WindowResult status) {
  switch (status) {
    case temporal_backend::WindowResult::READY: return "Ready";
    case temporal_backend::WindowResult::DISABLED: return "Off";
    case temporal_backend::WindowResult::INVALID_INPUT:
    case temporal_backend::WindowResult::HDR_FORMAT_UNSUPPORTED: return "Unsupported";
    case temporal_backend::WindowResult::FAILED: return "not running";
    case temporal_backend::WindowResult::HOST_GUI_FAILED: return "Host GUI composition unavailable";
    case temporal_backend::WindowResult::MEDIA_BASE_ONLY: return ui::text::kIndependentFgMediaBaseOnly;
    case temporal_backend::WindowResult::EXTERNAL_PENDING: break;
    case temporal_backend::WindowResult::WARMING:
    case temporal_backend::WindowResult::REPEATED: return "Waiting for first valid frame";
  }
  return "FG activity unconfirmed";
}

inline uint32_t StandaloneOutputFpsIfOwned(uintptr_t frontend, uint32_t fps) noexcept {
  if (fps == 0 || !temporal_callbacks_active.load(std::memory_order_acquire) || !EffectiveIndependentFgEnabled()) return 0;
  const auto output = output_framerate::MatchNativeSwapchain(frontend);
  return output && !OtherFgOwnsTemporalOutput(output)
      && fg::xefg::ReadExternalOwner(output) == fg::xefg::ObservedOwner::NONE ? fps : 0u;
}

inline uint32_t LiveStandaloneDxgiOutputFps(uintptr_t frontend) noexcept {
  return StandaloneOutputFpsIfOwned(frontend, ConfiguredIndependentFgOutputFps());
}

inline uint32_t StandaloneDxgiOutputFps(uintptr_t frontend, ui::independent_fg_panel::Owner backend,
                                        HWND window = nullptr, std::optional<uint32_t> selected_fps = {}) noexcept {
  const auto fps = StandaloneOutputFpsIfOwned(frontend, selected_fps.value_or(ConfiguredIndependentFgOutputFps()));
  if (fps == 0) return 0;
  RuntimeLock lock(runtime_mutex);
  const auto match = std::ranges::find_if(present_streams, [&](const auto& entry) {
    const auto& stream = entry.second;
    return stream.temporal_registered_frontend == frontend && stream.temporal_fg_owner
        && stream.temporal_fg_ui.owner == backend && (window == nullptr || window == stream.temporal_registered_window);
  });
  return match != present_streams.end() ? fps : 0u;
}

inline void UpdateDxgiFfxPacing(IDXGISwapChain4* chain, uint64_t generation) {
  namespace pacing = temporal_backend::ffx_pacing;
  uint32_t engine = UINT32_MAX;
  UINT bytes = sizeof(engine);
  if (chain == nullptr || generation == 0
      || FAILED(chain->GetPrivateData(kIndependentFrontendEngine, &bytes, &engine))
      || bytes != sizeof(engine) || engine != 0) return;
  const auto frontend = reinterpret_cast<uintptr_t>(chain);
  const auto fps = StandaloneDxgiOutputFps(frontend, ui::independent_fg_panel::Owner::NEXUS_FSR);
  // This source may be retained while the player changes an initially zero
  // cap. Retrying the source does not call Prepare or rewrite private data.
  const temporal_backend::OutputLimitRequestDxgi limit{.buffer_generation = generation, .target_fps = fps,
      .read_current = (fg::PinRuntimeCallback() ? &LiveStandaloneDxgiOutputFps : nullptr), .frontend = frontend};
  temporal_backend::OutputLimitRequestDxgi previous_limit;
  UINT limit_bytes = sizeof(previous_limit);
  const bool has_limit = SUCCEEDED(chain->GetPrivateData(temporal_backend::INDEPENDENT_FG_OUTPUT_LIMIT_REQUEST_DXGI,
                                                         &limit_bytes, &previous_limit)) && limit_bytes == sizeof(previous_limit);
  if (!has_limit || previous_limit != limit) {
    chain->SetPrivateData(temporal_backend::INDEPENDENT_FG_OUTPUT_LIMIT_REQUEST_DXGI, sizeof(limit), &limit);
  }
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
  }
  if (module == nullptr || module->apply_ffx_pacing_dxgi == nullptr) return;
  const auto settings = RequestedFfxPacing();
  pacing::Receipt receipt;
  module->apply_ffx_pacing_dxgi(chain, generation, &settings, &receipt);
  if (receipt.supported_fields == 0) return;
  RuntimeLock lock(runtime_mutex);
  const auto stream = std::ranges::find_if(present_streams, [chain](const auto& entry) {
    return entry.second.temporal_registered_frontend == reinterpret_cast<uintptr_t>(chain);
  });
  if (stream != present_streams.end()) stream->second.temporal_ffx_pacing = receipt;
}

inline bool PrepareIndependentDx11Frame(const temporal_backend::Dx11SourceFrame* source,
                                        temporal_backend::WindowFrameDx12* frame,
                                        temporal_backend::Dx11PrepareReceipt* receipt, void*) noexcept {
  try {
    UpdateDxgiFfxPacing(source->application, source->buffer_generation);
    return PrepareIndependentWindow(source->application, source, frame, nullptr, receipt);
  } catch (...) {
    return false;
  }
}

// The caller holds runtime_mutex and has matched the current application output.
inline std::optional<ui::independent_fg_panel::VfgOutputLimitObservation> ReadIndependentVfgOutputLimit(
    const PresentStream& stream, const output_framerate::OutputIdentity& output, int64_t now) noexcept {
  const auto& observed = stream.temporal_fg_ui.vfg_output_limit;
  if (!output || output.view != 0 || stream.application_output != output || !stream.temporal_fg_owner
      || stream.temporal_fg_ui.owner != ui::independent_fg_panel::Owner::NEXUS_VFG
      || !observed || !stream.temporal_vfg_status || observed->vfg_generation != stream.temporal_vfg_status->generation
      || observed->frontend != stream.temporal_registered_frontend
      || observed->buffer_generation != stream.temporal_fg_cadence.application_generation
      || (stream.temporal_vfg_source.buffer_generation != 0
          && observed->buffer_generation != stream.temporal_vfg_source.buffer_generation)
      || observed->observed_ns <= 0 || now < observed->observed_ns
      || now - observed->observed_ns > output_framerate::PresenterCadence::STALE_NS) return {};
  return observed;
}

inline std::optional<temporal_backend::OutputLimitStatus> ReadIndependentOutputLimit(
    const PresentStream& stream, const output_framerate::OutputIdentity& output, int64_t now) noexcept {
  using ui::independent_fg_panel::Owner;
  if (!output || output.view != 0 || stream.application_output != output || !stream.temporal_fg_owner) return {};
  if (stream.temporal_fg_ui.owner == Owner::NEXUS_VFG) {
    const auto vfg = ReadIndependentVfgOutputLimit(stream, output, now);
    if (!vfg) return {};
    return temporal_backend::OutputLimitStatus{vfg->target_fps, vfg->owner, vfg->software_waits, vfg->accepted_fps};
  }
  if (stream.temporal_registered_frontend == 0 || stream.temporal_fg_status_ns <= 0 || now < stream.temporal_fg_status_ns
      || now - stream.temporal_fg_status_ns > output_framerate::PresenterCadence::STALE_NS) return {};
  if (stream.temporal_fg_ui.owner == Owner::NEXUS_FSR && stream.temporal_fsr_output_limit
      && stream.temporal_fsr_output_limit->buffer_generation == stream.temporal_fg_cadence.application_generation) {
    return stream.temporal_fsr_output_limit->limit;
  }
  if (stream.temporal_fg_ui.owner == Owner::NEXUS_XEFG && stream.temporal_xefg_ui) {
    return stream.temporal_xefg_ui->output_limit;
  }
  return {};
}

inline void PublishIndependentWindowFrame(uintptr_t frontend, uint64_t buffer_generation,
    const temporal_backend::WindowReceiptDx12& receipt, HRESULT result,
    std::optional<uint64_t> submitted_id, double displayed_fps, int64_t display_age_ns, int64_t display_query_ns,
    bool* accepted_owner = nullptr, const temporal_backend::VfgStatusDxgi* vfg = nullptr,
    const temporal_backend::VfgOutputLimitDxgi* vfg_output_limit = nullptr,
    const temporal_backend::OutputLimitStatusDxgi* fsr_output_limit = nullptr,
    const temporal_backend::VfgPacingDxgi* vfg_pacing = nullptr,
    const temporal_backend::VfgDynamicStatusDxgi* vfg_dynamic = nullptr,
    const temporal_backend::dlss_mfg::LiveRateStatus* mfg_rate = nullptr) noexcept {
  if (frontend == 0) return;
  GuardHook([&] {
    RuntimeLock lock(runtime_mutex);
    const auto entry = std::ranges::find_if(present_streams, [frontend](const auto& item) {
      return item.second.temporal_registered_frontend == frontend;
    });
    if (entry == present_streams.end() || entry->second.temporal_registered_frontend == 0) return;
    if (accepted_owner != nullptr) {
      *accepted_owner = entry->second.temporal_fg_owner;
    }
    auto& actual = entry->second.temporal_fg_ui;
    const auto now = SteadyNowNs();
    using ui::independent_fg_panel::Owner;
    if (actual.owner == Owner::NEXUS_DLSS_MFG && !actual.dlss_game_streamline && result != DXGI_ERROR_WAS_STILL_DRAWING) {
      actual.dlss_rate = (result == S_OK && mfg_rate && entry->second.temporal_fg_owner
                              ? std::optional(*mfg_rate) : std::nullopt);
    }
    if (fsr_output_limit != nullptr && buffer_generation != 0 && fsr_output_limit->buffer_generation == buffer_generation
        && actual.owner == ui::independent_fg_panel::Owner::NEXUS_FSR && entry->second.temporal_fg_owner
        && (result == S_OK || result == DXGI_ERROR_WAS_STILL_DRAWING)) {
      entry->second.temporal_fsr_output_limit = *fsr_output_limit;
    } else {
      entry->second.temporal_fsr_output_limit.reset();
    }
    const auto source_generation = entry->second.temporal_vfg_source.buffer_generation;
    if (source_generation == 0 || source_generation == buffer_generation) {
      if (vfg_output_limit != nullptr && vfg != nullptr && vfg->generation != 0 && buffer_generation != 0
          && actual.owner == ui::independent_fg_panel::Owner::NEXUS_VFG && entry->second.temporal_fg_owner
          && (result == S_OK || result == DXGI_ERROR_WAS_STILL_DRAWING)) {
        actual.vfg_output_limit = ui::independent_fg_panel::VfgOutputLimitObservation{
            .target_fps = vfg_output_limit->target_fps, .owner = vfg_output_limit->owner,
            .software_waits = vfg_output_limit->software_waits, .accepted_fps = vfg_output_limit->accepted_fps,
            .frontend = frontend, .buffer_generation = buffer_generation,
            .vfg_generation = vfg->generation, .observed_ns = now};
      } else {
        actual.vfg_output_limit.reset();
      }
    }
    const bool vfg_window = WriterUsesVfg(actual);
    const bool vfg_streamline = vfg_window && actual.installed_engine == ui::independent_fg_panel::Engine::NVIDIA_DLSS_MFG;
    if (vfg_streamline && vfg == nullptr) {
      entry->second.temporal_vfg_pacing = {};
      actual.generated_submitted = false;
      actual.vfg_applied_multiplier.reset();
      actual.vfg_loaded_model.reset();
      actual.vfg_loaded_inference_backend.reset();
      actual.vfg_loaded_flow_short_side.reset();
    }
    if (vfg != nullptr && vfg_window) {
      auto& previous = entry->second.temporal_vfg_status;
      if (!previous.has_value() || previous->generation != vfg->generation) {
        ++entry->second.temporal_fg_pacing_reset;
        entry->second.temporal_fg_cadence.accepted = {};
      }
      previous = *vfg;
      entry->second.temporal_vfg_pacing = (vfg_pacing != nullptr && vfg_pacing->generation == vfg->generation
          && source_generation == buffer_generation && entry->second.temporal_fg_owner)
          ? *vfg_pacing : temporal_backend::VfgPacingDxgi{};
      const bool ready = actual.ObserveVfg(*vfg, entry->second.temporal_fg_owner,
                                           vfg_streamline ? &entry->second.temporal_vfg_pacing : nullptr);
      actual.vfg_dynamic.reset();
      const bool dynamic_requested = !vfg_streamline && independent_vfg_dynamic.load(std::memory_order_relaxed) != 0
          && entry->second.temporal_fg_owner;
      const bool was_dynamic = std::exchange(entry->second.temporal_fg_variable, dynamic_requested);
      if (dynamic_requested && vfg_dynamic != nullptr && vfg_dynamic->intent != 0 && entry->second.temporal_fg_owner
          && source_generation == buffer_generation && vfg_dynamic->generation == vfg->generation) {
        actual.vfg_dynamic = *vfg_dynamic;
      }
      if (dynamic_requested && entry->second.temporal_fg_owner) {
        actual.vfg_applied_multiplier = (actual.vfg_dynamic && actual.vfg_dynamic->applied
            ? std::optional(actual.vfg_dynamic->applied) : std::nullopt);
        actual.generated_submitted = actual.vfg_applied_multiplier.value_or(0) > 1 && ready;

        const auto measured = actual.vfg_dynamic.value_or(temporal_backend::VfgDynamicStatusDxgi{});
        const bool available = measured.rate_comparable && measured.accepted_fps > 0. && measured.accepted_multiplier >= 1.
            && measured.begin_ns > 0 && measured.end_ns > measured.begin_ns && measured.end_ns <= now;
        output_framerate::PublishIndependentVariable(entry->second.application_output, now, output_framerate::Snapshot{
            .available = available, .reason = (available ? output_framerate::Reason::kREADY : output_framerate::Reason::kWARMUP),
            .source = output_framerate::Source::INDEPENDENT_PHYSICAL, .source_generation = vfg->generation,
            .configuration_generation = measured.intent, .window_serial = measured.window_serial,
            .window_begin_ns = measured.begin_ns, .window_end_ns = measured.end_ns,
            .fps = measured.accepted_fps, .fps_mad = measured.proxy_error, .requested_multiplier = measured.desired,
            .observed_multiplier = measured.accepted_multiplier, .dynamic = true, .maximum_multiplier = measured.maximum,
            .multiplier_variable = true, .split_available = available,
            .split_fps = {measured.split_fps[0], measured.split_fps[1]},
            .rate_multiplier = measured.accepted_multiplier, .rate_comparable = available});
      } else if (was_dynamic) {
        output_framerate::PublishIndependentVariable(entry->second.application_output, 0);
      }
      if (result == DXGI_ERROR_WAS_STILL_DRAWING && actual.generated_submitted) {
        entry->second.temporal_fg_status_ns = now;
      }
    }
    const auto& vfg_source = entry->second.temporal_vfg_source;
    const auto input_source = fg::input::route.ForFrontend(frontend);
    const bool frayxel_application = actual.installed_engine == ui::independent_fg_panel::Engine::NVIDIA_DLSS_MFG
        && actual.dlss && actual.dlss->model == ui::independent_fg_panel::kDlssMfgFrayxelModel
        && input_source == fg::input::Source::NEXUS;
    const bool same_source = (vfg != nullptr || frayxel_application
        ? vfg_source.source_epoch != 0 && receipt.source_epoch == vfg_source.source_epoch
            && receipt.source_sequence == vfg_source.source_sequence && receipt.color_version == vfg_source.application_attempt
        : receipt.source_epoch == entry->second.temporal_epoch
            && receipt.source_sequence == entry->second.temporal_source.pair.current.source.sequence);
    auto& native = entry->second.native_input;
    // The queue may have read the pictures before Present reported a retry
    // or occlusion. Protect that work independently of display accounting.
    if (same_source && receipt.first_read_fence && receipt.first_read_value) {
      const temporal_backend::client::GuideSubmission::ReadPoint read{receipt.first_read_fence, receipt.first_read_value};
      if (auto* adjusted = entry->second.SrLayers(receipt.source_epoch, receipt.source_sequence)) {
        adjusted->hudless.MarkRead(read);
        adjusted->edited_hudless.MarkRead(read);
        adjusted->ui.MarkRead(read);
        adjusted->edited_ui.MarkRead(read);
      }
      if (native.lease) {
        native.hudless.MarkRead(read);
        native.edited_hudless.MarkRead(read);
        native.edited_ui.MarkRead(read);
        native.ui.MarkRead(read);
      }
      // An OFF transition stops new discovery but cannot cancel an already
      // scheduled read of this exact frame.
      if (const auto& layers = entry->second.discovered_layers; layers && layers->images.epoch == receipt.source_epoch
          && layers->images.sequence == receipt.source_sequence) {
        layers->images.hudless.MarkRead(read);
        layers->images.edited_hudless.MarkRead(read);
      }
    }
    if (result == DXGI_STATUS_OCCLUDED || result == DXGI_ERROR_WAS_STILL_DRAWING) return;
    using temporal_backend::WindowResult;
    auto status = receipt.result;
    if (result != S_OK) {
      status = WindowResult::FAILED;
    } else if (status == WindowResult::READY && (!receipt.first_color_read_submitted || !receipt.generation_scheduled)) {
      // An accepted base alone only describes the application Present.
      status = WindowResult::WARMING;
    }
    auto& cadence = entry->second.temporal_fg_cadence;
    if (cadence.application_generation != buffer_generation) {
      cadence = {.application_generation = buffer_generation};
    }
    if (result == S_OK) ++cadence.application_presents;
    cadence.submitted.Observe(submitted_id, now, false);
    cadence.displayed.PublishDisplay(displayed_fps, display_age_ns, display_query_ns);
    if (status == WindowResult::REPEATED) {
      // A re-presented source counts as a native accepted base, not as
      // generation evidence. It does not change the last source status.
      cadence.accepted.Observe(cadence.application_presents, submitted_id.value_or(0), now, false);
      return;
    }
    actual.first_color_read_submitted = result == S_OK && same_source && receipt.first_color_read_submitted;
    actual.generation_scheduled = result == S_OK && same_source && receipt.generation_scheduled;
    actual.consumed_input.reset();
    if (actual.first_color_read_submitted && actual.generation_scheduled) {
      if (input_source == fg::input::Source::NEXUS) {
        actual.consumed_input = fg::input::Source::NEXUS;
        const auto& stream = entry->second;
        const auto& probe = stream.game_input_probe;
        if (stream.temporal_fg_owner && stream.temporal_frontend == frontend && probe.binding.native_output
            && probe.binding.output == stream.application_output && probe.receiver == stream.application_output
            && !probe.observed.BlocksIndependent() && fg::input::route.Automatic()
            && !fg::input::route.AutomaticAdmitted() && RequestedIndependentFgEnabled()
            && output_framerate::ReadGameInputBinding(probe.binding.output.swapchain, now) == probe.binding
            && output_framerate::IsCurrentOutput(stream.application_output)) {
          fg::input::route.AdoptAutomatic({.frontend = frontend,
              .window = reinterpret_cast<uintptr_t>(stream.temporal_registered_window),
              .native_output = probe.binding.native_output});
        }
      } else if (native.Matches(entry->second.temporal_frontend, receipt.source_epoch, receipt.source_sequence)) {
        actual.consumed_input = native.lease.source;
      }
    }
    const auto prepared = std::exchange(entry->second.prepared_fg_motion, {});
    using MotionSource = temporal_backend::MotionSourceDx12;
    std::optional<MotionSource> motion;
    temporal_backend::AmdAnalysisUse amd_analysis;
    if (actual.first_color_read_submitted && actual.generation_scheduled
        && prepared.epoch == receipt.source_epoch && prepared.sequence == receipt.source_sequence) {
      motion = prepared.source;
      amd_analysis = prepared.amd_analysis;
      const auto& output = entry->second.application_output;
      if (prepared.application_sequence == entry->second.application_sequence
          && prepared.scene_motion != scene_feed::Source::NONE && !entry->second.temporal_media_source.associated) {
        scene_feed::Record(output, output.generation, prepared.application_sequence, scene_feed::Consumer::FG,
                           prepared.scene_motion, prepared.scene_depth);
      }
    } else if (result == S_OK && status == WindowResult::DISABLED) {
      motion = MotionSource::UNAVAILABLE;
    }
    entry->second.temporal_fg_motion = {.source = motion, .observed_ns = now,
                                        .configuration = configuration_generation.load(), .amd_analysis = amd_analysis};
    if (result == S_OK && status == WindowResult::DISABLED) actual.enabled = false;
    else if (actual.first_color_read_submitted || actual.generation_scheduled) actual.enabled = true;
    entry->second.temporal_fg_status = status;
    entry->second.temporal_fg_status_ns = now;
    if (result != S_OK || status == WindowResult::DISABLED || status == WindowResult::HOST_GUI_FAILED) {
      cadence.accepted = {};
    } else {
      cadence.accepted.Observe(cadence.application_presents, submitted_id.value_or(0), now, actual.generation_scheduled);
    }
  });
}

template <typename Source>
inline void AfterIndependentWindowFrame(
    const Source* source, const temporal_backend::WindowReceiptDx12* receipt, HRESULT result, void*) noexcept {
  if (source == nullptr || receipt == nullptr) return;
  std::optional<uint64_t> submitted_id;
  uint32_t engine = UINT32_MAX;
  UINT size = sizeof(engine);
  HWND window = nullptr;
  const bool matched = SUCCEEDED(source->application->GetPrivateData(kIndependentFrontendEngine, &size, &engine))
      && size == sizeof(engine) && engine <= kDlssMfgEngine
      && SUCCEEDED(source->application->GetHwnd(&window)) && window != nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  if constexpr (std::is_same_v<Source, temporal_dxgi::Dx12SourceFrame>) {
    namespace trace = temporal_backend::xefg_stage_timing;
    namespace gui = host_gui_dx12::internal;
    auto& capture = gui::gui_progress;
    const bool failed = receipt->result == temporal_backend::WindowResult::HOST_GUI_FAILED;
    const bool published = capture.frontend == source->application && std::string_view(capture.stage) == "published";
    if (matched && (failed || published) && bridge::IsCarrierProcess()) {
      static std::atomic_flag failure_logged{}, publication_logged{}, generation_logged{};
      const bool scheduled = result == S_OK && receipt->first_color_read_submitted && receipt->generation_scheduled;
      auto& reported = failed ? failure_logged : publication_logged;
      const bool first = !reported.test(std::memory_order_relaxed) && !reported.test_and_set(std::memory_order_relaxed);
      const bool first_group = !failed && scheduled && !generation_logged.test(std::memory_order_relaxed)
          && !generation_logged.test_and_set(std::memory_order_relaxed);
      if (first || first_group) {
        GuardHook([&] {
          temporal_dxgi::DevHostGuiFailure failure{};
          UINT bytes = sizeof(failure);
          const bool known = failed
              && SUCCEEDED(source->application->GetPrivateData(temporal_dxgi::DEV_HOST_GUI_FAILURE, &bytes, &failure))
              && bytes == sizeof(failure);
          failure.stage[sizeof(failure.stage) - 1] = 0;
          std::ostringstream message;
          message << "Carrier DX12 host GUI " << (failed ? "failed" : "published") << ": generation=" << source->buffer_generation
                  << " attempt=" << source->application_attempt << " engine=" << engine
                  << " frontend=" << (failed ? (known ? failure.stage : "unknown") : "accepted")
                  << " capture=" << (capture.frontend == source->application ? capture.stage : "unobserved")
                  << " last_clone=" << gui::gui_clone.load(std::memory_order_relaxed)
                  << " last_caller=" << gui::gui_caller.load(std::memory_order_relaxed)
                  << " host_ps=" << gui::gui_host_shader.load(std::memory_order_relaxed)
                  << " window_result=" << static_cast<uint32_t>(receipt->result)
                  << " present_hr=" << result << " first_read=" << receipt->first_color_read_submitted
                  << " scheduled=" << receipt->generation_scheduled;
          Log(reshade::log::level::info, message.str());
        });
      }
    }
    if (capture.frontend == source->application) capture = {};
    if (matched && (engine == 1u || engine == kDlssMfgEngine) && !UsesVfgGenerator(engine) && trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "StandaloneXeFGDx12ApplicationPresent", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source->application), "Frontend"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(window), "Window"),
          TraceLoggingUInt64(source->buffer_generation, "BufferGeneration"),
          TraceLoggingUInt64(source->application_attempt, "ApplicationAttempt"),
          TraceLoggingUInt64(receipt->source_epoch, "Epoch"), TraceLoggingUInt64(receipt->source_sequence, "Sequence"),
          TraceLoggingUInt64(receipt->color_version, "ColorVersion"),
          TraceLoggingUInt64(receipt->backend_sequence, "BackendSequence"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source->producer_fence), "BaseFence"),
          TraceLoggingUInt64(source->producer_value, "BaseFenceValue"),
          TraceLoggingInt32(result, "Result"),
          TraceLoggingUInt32(static_cast<uint32_t>(receipt->result), "WindowResult"));
    }
  }
#endif
  if (matched && result == S_OK && bridge::OutputInForeground(window)) {
    // Preserve the separate observed multiplier and accepted-role telemetry.
    UINT id = 0;
    if (SUCCEEDED(source->application->GetLastPresentCount(&id)) && id != 0) submitted_id = id;
  }
  bool accepted_owner = false;
  temporal_backend::VfgStatusDxgi vfg;
  UINT vfg_size = sizeof(vfg);
  const bool vfg_current = matched && (engine == kNvidiaVfgEngine || engine == kDlssMfgEngine)
      && SUCCEEDED(source->application->GetPrivateData(temporal_backend::NVIDIA_VFG_STATUS_DXGI, &vfg_size, &vfg))
      && vfg_size == sizeof(vfg);
  temporal_backend::VfgPacingDxgi vfg_pacing;
  UINT pacing_size = sizeof(vfg_pacing);
  const bool pacing_current = vfg_current
      && SUCCEEDED(source->application->GetPrivateData(temporal_backend::NVIDIA_VFG_PACING_DXGI, &pacing_size, &vfg_pacing))
      && pacing_size == sizeof(vfg_pacing) && vfg_pacing.generation == vfg.generation;
  temporal_backend::VfgOutputLimitDxgi vfg_output_limit;
  UINT limit_size = sizeof(vfg_output_limit);
  temporal_backend::VfgStatusDxgi verified_vfg;
  UINT verified_size = sizeof(verified_vfg);
  // The backend clears the limit record on generation changes. Reject a
  // generation change during the two independent DXGI private-data reads.
  const bool limit_current = vfg_current && engine == kNvidiaVfgEngine
      && SUCCEEDED(source->application->GetPrivateData(
          temporal_backend::NVIDIA_VFG_OUTPUT_LIMIT_DXGI, &limit_size, &vfg_output_limit))
      && limit_size == sizeof(vfg_output_limit)
      && SUCCEEDED(source->application->GetPrivateData(
          temporal_backend::NVIDIA_VFG_STATUS_DXGI, &verified_size, &verified_vfg))
      && verified_size == sizeof(verified_vfg) && verified_vfg.generation == vfg.generation;
  temporal_backend::VfgDynamicStatusDxgi vfg_dynamic;
  UINT dynamic_size = sizeof(vfg_dynamic);
  const bool dynamic_current = vfg_current && engine == kNvidiaVfgEngine
      && independent_vfg_dynamic.load(std::memory_order_relaxed) != 0
      && source->application->GetPrivateData(temporal_backend::NVIDIA_VFG_DYNAMIC_STATUS_DXGI, &dynamic_size, &vfg_dynamic) == S_OK
      && dynamic_size == sizeof(vfg_dynamic) && vfg_dynamic.generation == vfg.generation;
  temporal_backend::OutputLimitStatusDxgi fsr_limit;
  UINT fsr_size = sizeof(fsr_limit);
  const bool fsr_current = matched && engine == 0
      && SUCCEEDED(source->application->GetPrivateData(temporal_backend::INDEPENDENT_FG_OUTPUT_LIMIT_STATUS_DXGI,
                                                       &fsr_size, &fsr_limit)) && fsr_size == sizeof(fsr_limit)
      && fsr_limit.buffer_generation == source->buffer_generation;
  temporal_backend::dlss_mfg::LiveRateStatus rate;
  UINT rate_size = sizeof(rate);
  const bool rate_current = matched && engine == kDlssMfgEngine
      && source->application->GetPrivateData(temporal_backend::dlss_mfg::LIVE_RATE_DXGI, &rate_size, &rate) == S_OK
      && rate_size == sizeof(rate);
  PublishIndependentWindowFrame(reinterpret_cast<uintptr_t>(source->application), source->buffer_generation,
                                *receipt, result, submitted_id, 0., -1, 0, &accepted_owner, (vfg_current ? &vfg : nullptr),
                                (limit_current ? &vfg_output_limit : nullptr), (fsr_current ? &fsr_limit : nullptr),
                                (pacing_current ? &vfg_pacing : nullptr), (dynamic_current ? &vfg_dynamic : nullptr),
                                (rate_current ? &rate : nullptr));
  if (!matched) return;
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
  }
  if (module != nullptr && module->accepted_output_dxgi != nullptr) {
    // Bind only; the frontend worker reads its own SDK proxy after this returns.
    module->accepted_output_dxgi(source->application, window, source->buffer_generation, accepted_owner, nullptr);
  }
}

inline constexpr wchar_t INDEPENDENT_XEFG_DX12_DLL[] = L"libxess_fg.dll";
inline constexpr wchar_t INDEPENDENT_XELL_DX12_DLL[] = L"libxell.dll";

static std::shared_mutex standalone_xefg_retirement_mutex;
struct StandaloneXeFGRetirement {
  void* owner = nullptr;
  HWND window = nullptr;
  temporal_backend::standalone_xefg_present::RetirementScope scope;
  bool checking = false;
  bool automatic = false;
};
static std::vector<StandaloneXeFGRetirement> standalone_xefg_retirements;
static PTP_TIMER standalone_xefg_retirement_timer = nullptr;
static bool standalone_xefg_retirement_armed = false;

inline bool RetryStandaloneXeFGRetirements(bool automatic_only = false);
inline void CALLBACK PollStandaloneXeFGRetirements(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) noexcept;

// A replacement worker can finish after the game stops calling this window.
// Poll only DX11 operations in progress. A proxy lifetime notification may run
// from inside the final SDK Release, so it is not an async image-unload signal.
inline void ArmStandaloneXeFGRetirementLocked() noexcept {
  if (standalone_xefg_retirement_armed
      || !std::ranges::any_of(standalone_xefg_retirements, &StandaloneXeFGRetirement::automatic)) return;
  if (standalone_xefg_retirement_timer == nullptr) {
    if (!fg::PinRuntimeCallback()) return;
    standalone_xefg_retirement_timer = CreateThreadpoolTimer(&PollStandaloneXeFGRetirements, nullptr, nullptr);
    if (standalone_xefg_retirement_timer == nullptr) return;
  }
  constexpr int64_t delay = -25 * 10'000;  // Relative, in 100 ns units.
  const auto ticks = static_cast<uint64_t>(delay);
  FILETIME due{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
  standalone_xefg_retirement_armed = true;
  SetThreadpoolTimer(standalone_xefg_retirement_timer, &due, 0, 0);
}

inline void RetainStandaloneXeFGRetirement(void* owner, xefg_swapchain_result_t result, void* window) noexcept {
  const auto* candidate = static_cast<const temporal_backend::standalone_xefg_present::Owner*>(owner);
  const bool automatic = candidate->handoff != nullptr && candidate->handoff->setup.managed_dx11_bridge
      && result == XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
  std::unique_lock lock(standalone_xefg_retirement_mutex);
  const auto entry = std::ranges::find(standalone_xefg_retirements, owner, &StandaloneXeFGRetirement::owner);
  if (entry == standalone_xefg_retirements.end()) {
    standalone_xefg_retirements.push_back({.owner = owner, .window = static_cast<HWND>(window),
                                          .scope = candidate->retirement_scope, .automatic = automatic});
  } else {
    entry->automatic = automatic;
  }
  ArmStandaloneXeFGRetirementLocked();
}

inline auto PendingStandaloneXeFGWindowRetirement(HWND window) {
  using Scope = temporal_backend::standalone_xefg_present::RetirementScope;
  std::shared_lock lock(standalone_xefg_retirement_mutex);
  auto scope = Scope::NONE;
  for (const auto& retirement : standalone_xefg_retirements) {
    if (retirement.window != window) continue;
    if (retirement.scope == Scope::WINDOW) return Scope::WINDOW;
    scope = retirement.scope;
  }
  return scope;
}

inline void ReleaseRestoredStandaloneXeFGImages() noexcept {
  if (!native_game_xefg::active && !temporal_backend::standalone_xefg::compatibility::HasUnrestoredImage()) fg::xefg::ReleaseStandaloneImages();
}

inline bool RetryStandaloneXeFGRetirements(bool automatic_only) {
  std::vector<void*> retiring;
  {
    std::unique_lock lock(standalone_xefg_retirement_mutex);
    retiring.reserve(standalone_xefg_retirements.size());
    for (auto& entry : standalone_xefg_retirements) {
      if (entry.checking || (automatic_only && !entry.automatic)) continue;
      entry.checking = true;
      retiring.push_back(entry.owner);
    }
  }
  for (auto* owner : retiring) {
    // Leave the HWND reserved while TryDestroy checks the real proxy. It can
    // call the retention callback, so check it outside the registry lock.
    const bool finished = temporal_backend::standalone_xefg_present::TryDestroy(owner, automatic_only);
    if (finished) {
      ReleaseRestoredStandaloneXeFGImages();
    }
    {
      std::unique_lock lock(standalone_xefg_retirement_mutex);
      const auto entry = std::ranges::find(standalone_xefg_retirements, owner, &StandaloneXeFGRetirement::owner);
      if (finished) {
        standalone_xefg_retirements.erase(entry);
      } else {
        entry->checking = false;
      }
    }
  }
  std::shared_lock lock(standalone_xefg_retirement_mutex);
  return standalone_xefg_retirements.empty();
}

inline void CALLBACK PollStandaloneXeFGRetirements(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) noexcept {
  try {
    RetryStandaloneXeFGRetirements(true);
  } catch (...) {
    // Factory recovery can still retry a registered owner after an allocation failure.
  }
  std::unique_lock lock(standalone_xefg_retirement_mutex);
  standalone_xefg_retirement_armed = false;
  ArmStandaloneXeFGRetirementLocked();
}

inline auto RecheckStandaloneXeFGWindowRetirement(HWND window) {
  using Scope = temporal_backend::standalone_xefg_present::RetirementScope;
  const auto pending = PendingStandaloneXeFGWindowRetirement(window);
  if (pending == Scope::NONE) return pending;
  RetryStandaloneXeFGRetirements();
  const auto remaining = PendingStandaloneXeFGWindowRetirement(window);
  // The call already encountered an external refusal. Even if that SDK-only
  // retirement just finished, keep this creation with the original factory.
  return (remaining == Scope::NONE && pending == Scope::SDK_ONLY ? pending : remaining);
}

namespace scene_layers {
// References are borrowed under runtime_mutex. The owner's existing
// first-read receipt protects the actual snapshots after submission.
struct ForGeneration {
  const native_fg_input::Image* hudless = nullptr;
  const native_fg_input::Image* ui = nullptr;
  const hdr::PassSettings* transform = nullptr;
  ID3D12Fence* producer = nullptr;
  uint64_t value = 0;
};

inline ForGeneration Resolve(PresentStream& stream, const temporal_backend::WindowFrameDx12& frame,
                             D3D12_RESOURCE_DESC base, bool native) {
  const auto* adjusted = stream.SrLayers(frame.source_epoch, frame.source_sequence);
  const auto raster = stream.temporal_video_input;
  if (!adjusted && raster.width && (video::OutputRequested() || raster.width != base.Width || raster.height != base.Height)) {
    return {};
  }
  ForGeneration result;
  if (stream.layer_color_changed) {
    if (!stream.layer_transport.settings) return {};
    base.Format = stream.layer_transport.source_format;
    result.transform = &*stream.layer_transport.settings;
  }
  const auto select = [&](const native_fg_input::Receipt& receipt, bool edited, bool from_game) {
    const auto& clean = edited ? receipt.edited_hudless : receipt.hudless;
    if (clean.FitsLayer(base)) {
      result.hudless = &clean;
      if (!edited && !from_game && clean.snapshot) {
        result.producer = clean.snapshot->read.fence.Get();
        result.value = clean.snapshot->read.value;
      }
    }
    // A transfer of the complete and clean pictures preserves HUD coverage.
    // Applying it directly to a premultiplied overlay would not.
    if (!result.transform && (from_game || result.hudless)) {
      const auto& ui = edited && result.hudless ? receipt.edited_ui : receipt.ui;
      if (ui.FitsLayer(base)) result.ui = &ui;
    }
  };
  if (adjusted) {
    select(*adjusted, adjusted->edited_hudless.texture != nullptr, false);
  } else {
    if (native) select(stream.native_input, frame.nr_edited, true);
    if (!result.hudless && !stream.dlaa.written) {
      if (const auto* found = Current(stream.discovered_layers, frame.source_epoch, frame.source_sequence)) {
        select(*found, frame.nr_edited, false);
      }
    }
  }
  return result;
}
}  // namespace scene_layers

inline bool ResolveStandaloneFsrHudless(IDXGISwapChain4* application, const temporal_backend::WindowFrameDx12* frame,
                                        temporal_backend::FsrHudlessDx12* layer) noexcept {
  if (!application || !frame || !layer || frame->media.identified) return false;
  auto* base = frame->complete_base ? frame->complete_base : frame->final_color;
  if (!base) return false;
  try {
    const auto owner = reinterpret_cast<uintptr_t>(application);
    RuntimeLock lock(runtime_mutex);
    const auto entry = std::ranges::find_if(present_streams, [owner](const auto& item) {
      return item.second.temporal_frontend == owner;
    });
    if (entry == present_streams.end()) return false;
    auto& stream = entry->second;
    const auto selected = scene_layers::Resolve(stream, *frame, base->GetDesc(),
        stream.native_input.Matches(owner, frame->source_epoch, frame->source_sequence));
    if (!selected.hudless) return false;
    *layer = {.texture = selected.hudless->texture.Get(), .state = selected.hudless->state,
              .producer_fence = selected.producer, .producer_value = selected.value};
    if (selected.transform) {
      layer->color_transform = *selected.transform;
      layer->transform_color = true;
    }
    return true;
  } catch (...) {
    return false;
  }
}

inline void ResolveStandaloneXeFGInputs(const temporal_backend::WindowFrameDx12* frame, IDXGISwapChain4*,
    temporal_backend::standalone_xefg_present::FrameInputs* inputs, void*) noexcept {
  using namespace temporal_backend;
  try {
    if (frame == nullptr || inputs == nullptr || frame->media.identified || !inputs->complete_base_known) return;
    const auto actual_owner = standalone_xefg_frontend.load(std::memory_order_acquire);
    if (actual_owner == 0) return;
    RuntimeLock lock(runtime_mutex);
    const auto stream = std::ranges::find_if(present_streams, [&](const auto& item) {
      return item.second.temporal_frontend == actual_owner && item.second.temporal_epoch == frame->source_epoch
          && item.second.temporal_source.pair.current.source.sequence == frame->source_sequence;
    });
    if (stream == present_streams.end()) return;
    auto& state = stream->second;
    const float game_focal = scene_feed::Enabled() && state.scene_generation == scene_feed::Generation()
        ? state.scene_vertical_focal : 0.f;
    if (frame->nr_edited && state.temporal_delivery.edited && state.temporal_color_version == frame->color_version) {
      inputs->nr_workload = state.temporal_delivery.nr_workload;
    }
    const auto color = inputs->complete_base.texture->GetDesc();
    const auto& visible = state.temporal_source.pair.current.region;
    // SourceSize is in application pixels. The same normalized view maps
    // to the low-resolution guides and the post-VSR complete base.
    const auto raster = state.temporal_video_input;
    const auto width = raster.width ? raster.width : color.Width;
    const auto height = raster.height ? raster.height : color.Height;
    if (color.Width == 0 || color.Width > UINT32_MAX || color.Height == 0
        || visible.width == 0 || visible.height == 0 || uint64_t(visible.x) + visible.width > width
        || uint64_t(visible.y) + visible.height > height) return;
    const auto map_rectangle = [&](auto* resource) {
      if (resource->texture == nullptr) return true;
      const auto size = resource->texture->GetDesc();
      if (size.Width > UINT32_MAX) return false;
      const uint64_t left = uint64_t(visible.x) * size.Width, right = (uint64_t(visible.x) + visible.width) * size.Width;
      const uint64_t top = uint64_t(visible.y) * size.Height, bottom = (uint64_t(visible.y) + visible.height) * size.Height;
      if (left % width != 0 || right % width != 0
          || top % height != 0 || bottom % height != 0 || left == right || top == bottom) return false;
      resource->offset = {static_cast<uint32_t>(left / width), static_cast<uint32_t>(top / height)};
      resource->extent = {static_cast<uint32_t>((right - left) / width),
                          static_cast<uint32_t>((bottom - top) / height)};
      return true;
    };
    // The SDK interpolates only the common active region. Each texture's
    // mapping must land on exact texel boundaries.
    const auto map_inputs = [&] {
      if (!map_rectangle(&inputs->hudless)) inputs->hudless = {};
      if (!map_rectangle(&inputs->ui)) inputs->ui = {};
      return map_rectangle(&inputs->motion) && map_rectangle(&inputs->depth) && map_rectangle(&inputs->complete_base);
    };
    const auto matches = [&](const client::Delivery& delivery) {
      return delivery.HasGuides(frame->source_epoch, frame->source_sequence) && delivery.context != nullptr
             && delivery.guides.motion == frame->motion && delivery.guides.depth == frame->depth;
    };
    const auto& standalone = state.standalone_guides;
    const auto& input = state.native_input;
    const bool converted = input.Matches(actual_owner, frame->source_epoch, frame->source_sequence);
    // The presenter's own split GUI already owns the clean base and its UI.
    if (!inputs->ui.texture) {
      const auto layers = scene_layers::Resolve(state, *frame, color, converted);
      if (layers.hudless) {
        inputs->hudless.texture = layers.hudless->texture.Get();
        inputs->hudless.state = layers.hudless->state;
        inputs->hudless.producer_fence = layers.producer;
        inputs->hudless.producer_value = layers.value;
        if (layers.transform) inputs->hudless.color_transform = *layers.transform;
      }
      if (layers.ui) {
        inputs->ui.texture = layers.ui->texture.Get();
        inputs->ui.state = layers.ui->state;
      }
    }
    const auto& prepared = state.prepared_fg_motion;
    const auto* selected = (!converted && matches(state.temporal_delivery) ? &state.temporal_delivery : &standalone);
    std::optional<client::Delivery> mixed;
    const bool issued = prepared.xefg_motion.fence && prepared.epoch == frame->source_epoch
        && prepared.sequence == frame->source_sequence;
    if (issued) {
      const auto resolve_owner = [&](const auto& owner) -> const client::Delivery* {
        const auto& packet = owner.standalone ? standalone : state.temporal_delivery;
        if (!packet.context || packet.fence.Get() != owner.fence || packet.value != owner.value
            || !packet.HasGuides(frame->source_epoch, frame->source_sequence)) return nullptr;
        return &packet;
      };
      const auto* motion = resolve_owner(prepared.xefg_motion);
      const auto* depth = resolve_owner(prepared.xefg_depth);
      if (converted || !motion || !depth || motion->guides.motion != frame->motion || depth->guides.depth != frame->depth) return;
      selected = motion;
      if (motion != depth) {
        selected = &mixed.emplace(*motion);
        BindStandaloneFgDepth(*mixed, *depth);
        inputs->depth.producer_fence = depth->fence.Get();
        inputs->depth.producer_value = depth->value;
      }
    }
    const auto flow = (!converted && !matches(*selected) && selected->HasNativeMotion()
        ? state.standalone_submission.EstimatedMotion(*selected) : std::nullopt);
    const auto& delivery = (flow && matches(*flow) ? *flow : *selected);
    const auto& generator_camera = scene_feed::GeneratorCamera(delivery.generator_camera);
    const float focal = generator_camera.Focal(game_focal);
    const bool feed_lens = generator_camera.lens != GeneratorCameraSourceDx12::FIT || !(game_focal > 0.f);
    const bool shared_estimate = matches(delivery) && delivery.depth_policy && !delivery.native_depth;
    const auto& pair = state.temporal_source.pair;
    const bool scene_depth12 = state.MatchesSceneDepth12(delivery, frame->source_epoch, frame->source_sequence);
    const bool observed_motion = delivery.HasSceneMotion() && !delivery.discovered_sr_motion;
    const auto* scene = (observed_motion || (delivery.discovered_depth && !scene_depth12)
        ? StandaloneSceneFieldsDx11(state) : nullptr);
    if (observed_motion) {
      if (!pair.continuous || !pair.previous.source.sequence) return;
      // The fenced DX11 delivery owns the normalized guides. The observer
      // may have retired its originals before the presenter asks for them.
      // Sparse completion changes the final motion origin to reconstructed,
      // not the provenance of the decoded field or its matching depth camera.
      const bool completed_sparse_scene = scene && scene->coverage && scene->discovered_motion
          && delivery.reconstructed_motion && delivery.discovered_depth && scene->depth
          && delivery.native_depth_source == StandaloneDepthIdentity(reinterpret_cast<uint64_t>(scene->depth.Get()));
      if (scene && (!scene->motion || (delivery.discovered_motion != scene->discovered_motion && !completed_sparse_scene))) {
        scene = nullptr;
      }
    }
    // The producer has normalized and fenced D. The original camera DSV
    // can be forward-Z and the DX11 graph can already have retired its view.
    // Do not attach another depth target's projection to this delivery.
    if (delivery.discovered_depth && !scene_depth12 && scene && !observed_motion
        && (!scene->depth || delivery.native_depth_source != StandaloneDepthIdentity(reinterpret_cast<uint64_t>(scene->depth.Get())))) {
      scene = nullptr;
    }
    const bool shared_depth_with_supplied_motion = shared_estimate && delivery.motion_source == MotionSourceDx12::NATIVE;
    if (shared_estimate && (frame->motion == nullptr || frame->depth == nullptr || !delivery.guides.motion_ready
        || !delivery.guides.depth_ready || !pair.continuous || pair.previous.source.sequence == 0)) return;
    if (!shared_depth_with_supplied_motion && shared_estimate) {
      // The producer resolves missing pixels to a whole-domain plane before the Tag list can read it.
      const bool has_pair = frame->motion != nullptr && frame->depth != nullptr;
      const auto reference_sequence = pair.previous.source.sequence;
      if (delivery.motion_source != MotionSourceDx12::AMD_ESTIMATED
          && delivery.motion_source != MotionSourceDx12::NV_ESTIMATED) return;
      const auto projection = standalone_xefg_camera::VirtualCamera::Projection(visible.width, visible.height, focal);
      if (has_pair) {
        const auto motion = frame->motion->GetDesc();
        const auto depth = frame->depth->GetDesc();
        if (motion.Width != width || motion.Height != height
            || depth.Width != width || depth.Height != height
            || reference_sequence == 0 || !map_inputs()) return;
        inputs->guides_fence = delivery.fence.Get();
        inputs->guides_value = delivery.value;
        inputs->early_guides = delivery.xefg_snapshot;
        inputs->estimate_reference_sequence = reference_sequence;
        inputs->shared_depth_policy = delivery.depth_policy;
      }
      std::ranges::copy(standalone_xefg_camera::VirtualCamera::VIEW, inputs->camera.view);
      std::ranges::copy(projection, inputs->camera.projection);
      inputs->camera.ApplyGeneratorCamera(generator_camera, frame->discontinuity || delivery.reset, feed_lens);
      // Use zero SDK offsets for estimates on the presented scene raster.
      // Native motion keeps its own phase contract.
      inputs->camera.jitter_pixels = std::array{0.f, 0.f};
      inputs->camera.domain = standalone_xefg::CameraDomain::ESTIMATED_GUIDES;
      inputs->camera.available = true;
      inputs->camera_read.stage = CameraReadStageDx12::READY;
      inputs->motion.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      inputs->depth.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      // XeFG takes displacements in pixels of the motion texture, even
      // for a smaller active rectangle or a higher-resolution color.
      inputs->motion_scale_x = static_cast<float>(width);
      inputs->motion_scale_y = static_cast<float>(height);
      return;
    }
    if (frame->motion == nullptr || frame->depth == nullptr) return;
    if (!matches(delivery)) return;
    const auto& module = *delivery.context->module;
    auto* const producer = delivery.context->native;
    // Take provenance from the delivery the window actually selected,
    // including the shared NR bridge. A reused texture or ring slot is
    // insufficient to identify an earlier readback's source frame.
    state.standalone_depth_sources[frame->source_sequence % state.standalone_depth_sources.size()] = {
        .frame = {frame->source_epoch, frame->source_sequence},
        .producer = producer,
        .resource = (delivery.native_depth && !mixed ? delivery.native_depth_source : 0)};
    inputs->guides_fence = delivery.fence.Get();
    inputs->guides_value = delivery.value;
    namespace camera_source = standalone_camera_source;
    const auto& explicit_delivery = state.standalone_explicit_camera;
    const auto& explicit_receipt = explicit_delivery.camera;
    const bool explicit_camera = explicit_receipt && explicit_receipt->confirmed
        && explicit_receipt->constants && !explicit_receipt->pending_write
        && explicit_receipt->configuration == configuration_generation.load(std::memory_order_relaxed)
        && explicit_delivery.frame == standalone_xefg_camera::FrameId{frame->source_epoch, frame->source_sequence}
        && explicit_delivery.fence == delivery.fence.Get() && explicit_delivery.value == delivery.value
        && delivery.HasGameMotion()
        && explicit_delivery.native_motion != 0 && explicit_delivery.native_motion == delivery.native_motion_source
        && (shared_depth_with_supplied_motion || (delivery.native_depth && delivery.native_depth_convention_known
            && explicit_delivery.native_depth != 0 && explicit_delivery.native_depth == delivery.native_depth_source
            && delivery.native_depth_inverted == explicit_receipt->constants->depth_inverted));
    if (state.standalone_camera_samples_epoch != frame->source_epoch) {
      state.standalone_camera_samples_epoch = frame->source_epoch;
      state.standalone_camera_samples_sequence = 0;
    }
    if (!explicit_camera && !mixed && !delivery.context->native_only && module.read_camera_samples != nullptr) {
      CameraSamplesDx12 completed;
      if (module.read_camera_samples(producer, frame->source_epoch, frame->source_sequence, &completed)
          && completed.current.epoch == frame->source_epoch && completed.previous.epoch == frame->source_epoch
          && completed.current.sequence > state.standalone_camera_samples_sequence
          && completed.current.depth == CameraSampleDepthDx12::NATIVE_DEVICE
          && completed.previous.depth == CameraSampleDepthDx12::NATIVE_DEVICE) {
        state.standalone_camera_samples_sequence = completed.current.sequence;
        const auto& previous = state.standalone_camera_frames[completed.previous.sequence % state.standalone_camera_frames.size()];
        const auto& current = state.standalone_camera_frames[completed.current.sequence % state.standalone_camera_frames.size()];
        const auto matches_depth = [&](const camera_source::FrameView& view) {
          const auto& depth = state.standalone_depth_sources[view.frame.sequence % state.standalone_depth_sources.size()];
          return depth.frame == view.frame && depth.producer == producer && depth.resource != 0
              && depth.resource == StandaloneDepthIdentity(view.surface.depth_resource);
        };
        if (previous && current && previous->frame == standalone_xefg_camera::FrameId{completed.previous.epoch, completed.previous.sequence}
            && current->frame == standalone_xefg_camera::FrameId{completed.current.epoch, completed.current.sequence}
            && matches_depth(*previous) && matches_depth(*current)) {
          std::array<standalone_xefg_camera::Sample, CAMERA_SAMPLE_COUNT_DX12> samples;
          static_assert(sizeof(samples) == sizeof(completed.samples));
          std::memcpy(samples.data(), completed.samples, sizeof(samples));
          for (auto& sample : samples) {
            sample.current_depth = (completed.current.native_depth_inverted ? sample.current_depth : 1.f - sample.current_depth);
            sample.previous_depth = (completed.previous.native_depth_inverted ? sample.previous_depth : 1.f - sample.previous_depth);
          }
          camera_source::observer.ValidateCompleted({.previous = *previous, .current = *current,
              .samples = samples, .raw_native_depth = true});
        }
      }
    }
    const auto& current_view = state.standalone_camera_frames[frame->source_sequence % state.standalone_camera_frames.size()];
    if (!explicit_camera && current_view
        && current_view->frame == standalone_xefg_camera::FrameId{frame->source_epoch, frame->source_sequence}) {
      state.standalone_camera = camera_source::observer.FreezeSnapshot(*current_view);
    }
    CameraEstimateDx12 camera;
    bool camera_ready = false, feed_approximation = false, feed_projection = false;
    const bool observed_camera = !explicit_camera && state.standalone_camera
        && state.standalone_camera->frame.frame == standalone_xefg_camera::FrameId{frame->source_epoch, frame->source_sequence}
        && (shared_depth_with_supplied_motion
            ? current_view && state.standalone_camera->frame == *current_view
            : delivery.native_depth && delivery.native_depth_convention_known
                && delivery.native_depth_source == StandaloneDepthIdentity(state.standalone_camera->frame.surface.depth_resource)
                && delivery.native_depth_inverted
                    == (state.standalone_camera->depth_direction == camera_source::DepthDirection::REVERSED));
    const bool estimated_motion = delivery.motion_source == MotionSourceDx12::AMD_ESTIMATED
        || delivery.motion_source == MotionSourceDx12::NV_ESTIMATED;
    const bool estimated_with_depth = estimated_motion && delivery.SuppliedDepth()
        && delivery.native_depth_source != 0 && pair.continuous && pair.previous.source.sequence != 0;
    const bool supplied_motion_with_depth = delivery.SuppliedMotion() && delivery.SuppliedDepth();
    if (explicit_camera || observed_camera) {
      const auto& view = (explicit_camera ? explicit_receipt->constants->view : state.standalone_camera->view);
      const auto& projection = (explicit_camera ? explicit_receipt->constants->projection : state.standalone_camera->projection);
      std::ranges::copy(view, camera.view);
      std::ranges::copy(projection, camera.projection);
      const bool inverted = (explicit_camera ? explicit_receipt->constants->depth_inverted
          : state.standalone_camera->depth_direction == camera_source::DepthDirection::REVERSED);
      if (!inverted) {
        // The guide output is near-one; use the matching reverse-Z projection.
        for (size_t row = 0; row < 4; ++row) {
          camera.projection[4 * row + 2] = camera.projection[4 * row + 3] - camera.projection[4 * row + 2];
        }
      }
      camera.epoch = frame->source_epoch;
      camera.sequence = frame->source_sequence;
      const auto& visible = state.temporal_source.pair.current.region;
      camera.visible_x = visible.x;
      camera.visible_y = visible.y;
      camera.visible_width = visible.width;
      camera.visible_height = visible.height;
      camera.reset_history = explicit_camera && explicit_receipt->constants->reset;
      inputs->camera_read.stage = CameraReadStageDx12::READY;
      camera_ready = true;
    } else if (estimated_with_depth || shared_depth_with_supplied_motion || supplied_motion_with_depth) {
      // The matched guide output is already in screen space. Keep the
      // approximation independent of camera fitting and SDK pair ownership.
      std::ranges::copy(standalone_xefg_camera::VirtualCamera::VIEW, camera.view);
      // The validated UE4 projection is already reverse-Z and unjittered.
      // Clip-to-previous is a reprojection, not a world-to-view matrix.
      const auto* projection = scene && scene->camera_known ? &scene->view_to_clip : nullptr;
      if (!projection && delivery.carrier_projection) projection = &*delivery.carrier_projection;
      feed_approximation = true;
      feed_projection = !projection && feed_lens;
      if (projection) {
        std::ranges::copy(*projection, camera.projection);
        if (delivery.HasSceneMotion()) {
          inputs->camera.clip_to_previous = scene && scene->camera_known
              ? std::optional{scene->clip_to_previous} : state.carrier_depth12.clip_to_previous;
        }
      } else {
        std::ranges::copy(standalone_xefg_camera::VirtualCamera::Projection(visible.width, visible.height, focal),
                          camera.projection);
      }
      camera.epoch = frame->source_epoch;
      camera.sequence = frame->source_sequence;
      camera.visible_x = visible.x;
      camera.visible_y = visible.y;
      camera.visible_width = visible.width;
      camera.visible_height = visible.height;
      camera.reset_history = delivery.reset;
      inputs->camera_read.stage = CameraReadStageDx12::DISABLED;
      // Carrier can switch between reconstructed vectors and optical flow
      // without changing the camera used by the interpolation history.
      const bool carrier = delivery.carrier_depth.resource_generation != 0 || delivery.carrier_projection.has_value();
      const bool estimated_domain = carrier ? projection == nullptr : estimated_motion;
      inputs->camera.domain = (estimated_domain ? standalone_xefg::CameraDomain::ESTIMATED_GUIDES
                                               : standalone_xefg::CameraDomain::SR_APPROXIMATION);
      camera_ready = true;
    } else if (delivery.native_depth && !delivery.native_depth_convention_known) {
      inputs->camera_read.stage = CameraReadStageDx12::CPU_SOURCE_UNAVAILABLE;
    } else if (module.read_camera_with_device_depth != nullptr) {
      camera_ready = module.read_camera_with_device_depth(producer, frame->source_epoch, frame->source_sequence,
          &camera, &inputs->camera_read, &inputs->depth_map);
    } else if (module.read_camera_with_status != nullptr) {
      camera_ready = module.read_camera_with_status(producer, frame->source_epoch, frame->source_sequence,
                                                    &camera, &inputs->camera_read);
    } else if (module.read_camera != nullptr) {
      camera_ready = module.read_camera(producer, frame->source_epoch, frame->source_sequence, &camera);
    }
    if (!camera_ready || camera.epoch != frame->source_epoch || camera.sequence != frame->source_sequence) return;
    const auto motion = frame->motion->GetDesc();
    const auto depth = frame->depth->GetDesc();
    if (camera.visible_x != visible.x || camera.visible_y != visible.y || camera.visible_width != visible.width
        || camera.visible_height != visible.height || motion.Width != depth.Width || motion.Height != depth.Height
        || !map_inputs()) return;
    std::optional<std::array<float, 2>> jitter;
    if (explicit_camera) {
      jitter = std::array{explicit_receipt->constants->jitter_x, explicit_receipt->constants->jitter_y};
    } else if (estimated_with_depth) {
      jitter = std::array{0.f, 0.f};
      inputs->estimate_reference_sequence = pair.previous.source.sequence;
      // This copy already contains normalized device depth. Only the
      // synthetic-depth path above requires relative depth conversion.
      if (scene_depth12) inputs->early_guides = delivery.xefg_snapshot;
    } else if (delivery.game_motion_phase_known && delivery.HasGameMotion()) {
      jitter = delivery.native_jitter_pixels;
    } else if (scene && XeFGScenePhaseSupported(*scene)) {
      jitter = std::array{scene->jitter_x, scene->jitter_y};
    } else if (delivery.native_pair_capture != 0) {
      jitter = delivery.native_jitter_pixels;
    } else if ((shared_depth_with_supplied_motion || supplied_motion_with_depth) && delivery.raster_jitter_uv) {
      const auto& phase = *delivery.raster_jitter_uv;
      jitter = std::array{phase[0] * static_cast<float>(width), phase[1] * static_cast<float>(height)};
    } else if (current_view && current_view->frame == standalone_xefg_camera::FrameId{camera.epoch, camera.sequence}
               && current_view->jitter_ndc && (shared_depth_with_supplied_motion
                   || (delivery.native_depth && delivery.native_depth_source != 0
                       && delivery.native_depth_source == StandaloneDepthIdentity(current_view->surface.depth_resource)))) {
      const auto& view = *current_view;
      jitter = std::array{.5f * (*view.jitter_ndc)[0] * view.surface.viewport.width,
                          -.5f * (*view.jitter_ndc)[1] * view.surface.viewport.height};
    }
    if (!jitter || std::ranges::any_of(*jitter, [](float value) { return !std::isfinite(value) || std::abs(value) > .5f; })) {
      // Independent XeFG runs without JITTERED_MV. Zero is an SDK offset
      // for the de-jittered UV field, never a measured game phase.
      if (delivery.motion_source == MotionSourceDx12::NATIVE) jitter = std::array{0.f, 0.f};
      else if (jitter) return;
    }
    if (shared_depth_with_supplied_motion) {
      const auto depth_scale = standalone_xefg_camera::internal::RelativeDeviceDepthScale(camera.projection);
      if (!jitter || !depth_scale) return;
      inputs->shared_depth_policy = delivery.depth_policy;
      inputs->relative_depth_device_scale = *depth_scale;
      inputs->estimate_reference_sequence = pair.previous.source.sequence;
    }
    std::copy(std::begin(camera.view), std::end(camera.view), std::begin(inputs->camera.view));
    std::copy(std::begin(camera.projection), std::end(camera.projection), std::begin(inputs->camera.projection));
    if (feed_approximation) {
      inputs->camera.ApplyGeneratorCamera(generator_camera, frame->discontinuity || camera.reset_history, feed_projection);
    }
    inputs->camera.jitter_pixels = jitter;
    inputs->camera.available = true;
    inputs->camera.reset_history = camera.reset_history;
    inputs->motion.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    inputs->depth.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    inputs->motion_scale_x = static_cast<float>(motion.Width);
    inputs->motion_scale_y = static_cast<float>(motion.Height);
    // Use the same owner as the game sleep hook. Editing the next engine in
    // the menu must not transfer a running window's low-latency token.
    if (converted && !sl_game::output_reflex.load(std::memory_order_acquire)
        && input.lease.source == fg::input::Source::DLSS_G
        && fg::native_reflex::active.load(std::memory_order_acquire) && input.lease == fg::input::route.Current()) {
      inputs->reflex_input = input.lease;
      inputs->reflex_token = static_cast<uint32_t>(input.token);
    }
    if (explicit_camera) {
      static std::atomic_bool logged_streamline_camera = false;
      if (!logged_streamline_camera.exchange(true)) {
        Log(reshade::log::level::info, "Independent XeFG accepted Streamline camera: viewport="
            + std::to_string(explicit_receipt->viewport) + " token_frame=" + std::to_string(explicit_receipt->frame)
            + " source_epoch=" + std::to_string(frame->source_epoch)
            + " source_sequence=" + std::to_string(frame->source_sequence));
      }
    }
  } catch (...) {
    return;
  }
}
inline void RememberStandaloneXeFGSettings(void* context) noexcept {
  GuardHook([&] {
    const auto frontend = standalone_xefg_frontend.load(std::memory_order_acquire);
    if (frontend == 0) return;
    const auto revision = fg_route_state.revision.load(std::memory_order_acquire);
    auto facts = temporal_backend::standalone_xefg_present::QueryDiagnostics(context);
    RuntimeLock lock(runtime_mutex);
    if (standalone_xefg_frontend.load(std::memory_order_acquire) != frontend) return;
    // Pausing interpolation does not detach this window's Intel presenter.
    const auto current = std::ranges::find_if(present_streams, [frontend](const auto& item) {
      return item.second.temporal_registered_frontend == frontend
             && item.second.temporal_fg_ui.installed_engine == ui::independent_fg_panel::Engine::INTEL_XEFG;
    });
    if (current != present_streams.end()) {
      auto& stream = current->second;
      using temporal_backend::PacingOwner;
      if (!stream.temporal_fg_owner) facts.pacing_owner = PacingOwner::UNCONFIRMED;
      if (facts.tensor_active && !std::exchange(stream.temporal_xefg_tensor_logged, true)) {
        Log(reshade::log::level::info, "Independent XeFG submitted Tensor Core kernels");
      }
      if (facts.pacing_owner == PacingOwner::UNCONFIRMED && stream.temporal_xefg_ui
          && stream.temporal_xefg_ui->pacing_owner != PacingOwner::UNCONFIRMED) {
        ++stream.temporal_fg_pacing_reset;
      }
      const auto requested = RequestedStandaloneXeFGSettings(false, facts.initial_rate ? &*facts.initial_rate : nullptr);
      const bool dynamic_requested = stream.temporal_fg_owner && !stream.temporal_fg_ui.dlss && requested.dynamic.enabled;
      const bool was_dynamic = std::exchange(stream.temporal_fg_variable, dynamic_requested);
      if (dynamic_requested) {
        const auto& measured = facts.dynamic;
        const auto now = SteadyNowNs();
        const bool available = measured.intent != 0 && measured.window_serial != 0 && measured.physical_fps > 0.
            && measured.multiplier_observed >= 1. && measured.window_begin_ns > 0
            && measured.window_end_ns > measured.window_begin_ns && measured.window_end_ns <= now;
        output_framerate::PublishIndependentVariable(stream.application_output, now, output_framerate::Snapshot{
            .available = available, .reason = (available ? output_framerate::Reason::kREADY : output_framerate::Reason::kWARMUP),
            .source = (measured.evidence == temporal_backend::dynamic_fg::Evidence::STREAMLINE_REPORTED
                ? output_framerate::Source::INDEPENDENT_STREAMLINE : output_framerate::Source::INDEPENDENT_PHYSICAL),
            .source_generation = stream.temporal_fg_cadence.application_generation,
            .configuration_generation = measured.intent, .window_serial = measured.window_serial,
            .window_begin_ns = measured.window_begin_ns, .window_end_ns = measured.window_end_ns,
            .fps = measured.physical_fps, .fps_mad = measured.proxy_error, .requested_multiplier = measured.desired,
            .observed_multiplier = measured.multiplier_observed, .dynamic = true,
            .maximum_multiplier = requested.dynamic.maximum,
            .multiplier_variable = true, .split_available = available, .split_fps = measured.split_fps,
            .rate_multiplier = measured.multiplier_observed, .rate_comparable = available});
      } else if (was_dynamic) {
        output_framerate::PublishIndependentVariable(stream.application_output, 0);
      }
      stream.temporal_fg_ui.intel_device_max = facts.settings.device_max_interpolations;
      stream.temporal_fg_ui.intel_receiver_max = facts.settings.managed_receiver_interpolations;
      stream.temporal_xefg_settings_revision = CurrentFgRouteRevision(revision) ? revision : 0;
      stream.temporal_xefg_ui = std::move(facts);
    }
  });
}

enum class StandaloneXeFGHandoff { NONE, DX12, DX11, DX11_LEGACY };

// A retained SDK session can outlive its frontend and still read its settings.
// These callbacks refer to the same immutable candidate until the verified
// migration is persisted; they never modify the dormant MFG setting group.
class LegacyMfgWindow final : public temporal_backend::dlss_mfg::WindowLifecycle {
  using Identity = temporal_backend::legacy_xefg::Identity;
  using Delivery = temporal_backend::legacy_xefg::Delivery;
  using Creation = temporal_backend::legacy_xefg::Creation;
 public:
  LegacyMfgWindow(Identity identity, fg_route_config::LegacyMfgCandidate candidate, fg::input::Source selected)
      : id(identity), values(std::move(candidate)), input(selected), attempt_(identity) {}
  const Identity id;
  fg_route_config::LegacyMfgCandidate values;
  const fg::input::Source input;
  const std::shared_ptr<std::atomic_bool> current = std::make_shared<std::atomic_bool>(true);
  std::atomic_bool attached{false};
  std::weak_ptr<void> sdk, session;
  bool resources_created = false;
  bool window_created = false;

  static uint32_t Rate(const void* ptr) noexcept {
    const auto& self = *static_cast<const LegacyMfgWindow*>(ptr);
    return LegacyFgRoutePromoted(self.id.request) ? dlss_mfg_multiplier.load(std::memory_order_relaxed) : self.values.multiplier;
  }
  static temporal_backend::dlss_mfg::DynamicOptions Dynamic(const void* ptr) noexcept {
    const auto& self = *static_cast<const LegacyMfgWindow*>(ptr);
    if (LegacyFgRoutePromoted(self.id.request)) return ReadDlssMfgDynamic();
    return self.values.dynamic ? temporal_backend::dlss_mfg::DynamicOptions{
        true, self.values.dynamic_target, self.values.dynamic_maximum} : temporal_backend::dlss_mfg::DynamicOptions{};
  }
  static std::optional<uint32_t> Limit(const void* ptr) noexcept {
    const auto& self = *static_cast<const LegacyMfgWindow*>(ptr);
    if (LegacyFgRoutePromoted(self.id.request)) return ReadStreamlineReflexLimit();
    const auto initial = streamline_startup_cap.load(std::memory_order_acquire);
    const auto saved = driver_game_settings::saved_limit.load(std::memory_order_acquire);
    return temporal_backend::dlss_mfg::ReflexLimit(self.values.limiter != 0, self.values.limit_fps,
        initial == UINT32_MAX ? 0u : initial, saved == UINT32_MAX ? std::nullopt : std::optional(saved));
  }
  void Presented(HRESULT hr, bool generated) noexcept override {
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
    if (resolved_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    if (hr != S_OK) { delivery_ = Delivery::UNKNOWN; return; }
    delivery_ = generated ? Delivery::INTERPOLATED : Delivery::BASE_ONLY;
    if (attached && Current() && attempt_.Confirm(id, delivery_)) {
      resolved_.store(true, std::memory_order_release);
      ConfirmLegacyFgRoute(id.request, values, current);
    }
  }
  void Retired(bool complete) noexcept override { retired_.store(complete, std::memory_order_release); }
  bool Current() const noexcept {
    return current->load(std::memory_order_acquire) && CurrentFgRouteRevision(id.request) && input == fg::input::route.FactorySource();
  }
  bool TakeFallback(bool competing) noexcept {
    using namespace temporal_backend::legacy_xefg;
    const bool gone = (!window_created || retired_.load(std::memory_order_acquire)) && sdk.expired() && session.expired()
        && !fg::xefg::HasStandaloneReservation();
    std::lock_guard lock(mutex_);
    return Current() && attempt_.TakeFallback(id, {gone ? (resources_created ? Creation::RETIRED : Creation::NO_RESOURCES)
                                                      : Creation::OUTSTANDING, delivery_, competing});
  }
 private:
  std::mutex mutex_;
  temporal_backend::legacy_xefg::Attempt attempt_;
  std::atomic_bool retired_{false}, resolved_{false};
  Delivery delivery_ = Delivery::NONE;
};

// Requests are registered only at window creation, not on the frame path.
// A later factory call for this HWND invalidates the previous generation.
inline std::shared_ptr<LegacyMfgWindow> BeginLegacyMfgWindow(HWND window, const fg_route_config::Intent& intent, bool eligible,
    const std::shared_ptr<std::atomic_bool>& implicit_request = {}) {
  auto candidate = intent.candidate;
  if (eligible && candidate.linked_limit_fps && !HoldingRuntimeLock()) {
    RuntimeLock runtime_lock(runtime_mutex);
    const auto frontend = standalone_xefg_frontend.load(std::memory_order_acquire);
    for (const auto& [key, stream] : present_streams) {
      if (frontend && frontend == stream.temporal_registered_frontend && window == stream.temporal_registered_window
          && stream.temporal_fg_owner && stream.temporal_xefg_ui && stream.temporal_xefg_settings_revision == intent.revision
          && stream.temporal_fg_ui.installed_engine == ui::independent_fg_panel::Engine::INTEL_XEFG) {
        const auto verified = stream.temporal_xefg_ui->verified_linked_output_fps;
        if (verified) candidate = fg_route_config::WithVerifiedLinkedLimit(candidate, verified, true, true);
        break;
      }
    }
  }
  static std::mutex mutex;
  static std::map<HWND, std::weak_ptr<std::atomic_bool>> windows;
  static uint64_t generation = 0;
  std::lock_guard lock(mutex);
  const auto it = windows.find(window);
  if (it != windows.end()) {
    if (const auto previous = it->second.lock()) previous->store(false, std::memory_order_release);
    windows.erase(it);
  }
  if (!eligible && !implicit_request) return {};
  std::erase_if(windows, [](const auto& item) { return item.second.expired(); });
  if (implicit_request) {
    windows[window] = implicit_request;
    return {};
  }
  auto route = std::make_shared<LegacyMfgWindow>(temporal_backend::legacy_xefg::Identity{
      reinterpret_cast<uintptr_t>(window), ++generation, intent.revision}, std::move(candidate), fg::input::route.FactorySource());
  windows[window] = route->current;
  return route;
}

// Bounds the project's default only. A live explicit RHI or menu rate retains its original intent.
inline bool ImplicitMfgRate() noexcept {
  return !ReadInitialMfgPreferences().fixed;
}
inline bool ImplicitDynamicMfgRate() noexcept {
  return dlss_mfg_implicit_auto.load(std::memory_order_acquire);
}

using InitialXeSSAdmission = temporal_backend::standalone_xefg::streamline::InitialXeSSAdmission;

class NexusStreamlineSession;
// Synchronous transfer between two factory calls on the Carrier publisher.
// The caller owns the queue across Begin/End. Never retain a back buffer,
// swap chain or SDK object in TLS, including on an abandoned transaction.
struct CarrierOutputRebind {
  HWND window = nullptr;
  uint64_t generation = 0, epoch = 0, revision = 0;
  IUnknown* queue = nullptr;
  ID3D12Device* device = nullptr;
  uint32_t fg = 0, quality = 0;
  ui::independent_fg_panel::DlssMfgChoice choice{};
  bool previous_mfg = false, attempted = false;
  NexusStreamlineSession* reserved = nullptr;
  IUnknown* installed = nullptr;

  bridge::StreamlineOutput Target() const noexcept {
    return {.window = window, .queue = queue, .device = device, .generation = generation, .epoch = epoch};
  }

  bool Current() const noexcept {
    if (!window || !hooks_enabled.load(std::memory_order_acquire) || shutting_down.load(std::memory_order_acquire)) return false;
    const auto frame = bridge::ReadSourceIdentity();
    return frame && !frame->visible && !frame->editing && frame->publisher_thread == GetCurrentThreadId()
        && frame->output_window == reinterpret_cast<uintptr_t>(window)
        && frame->generation == generation && frame->display_epoch == epoch;
  }

  bool Matches(IDXGISwapChain3* chain) const noexcept {
    HWND actual = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Device> owner;
    return chain && chain->GetHwnd(&actual) == S_OK && actual == window
        && SUCCEEDED(chain->GetDevice(IID_PPV_ARGS(&owner)))
        && renodx::utils::directx::SameNativeObject(owner.Get(), device);
  }
};
inline thread_local CarrierOutputRebind carrier_output_rebind;

inline bool BeginCarrierOutputRebind(IDXGISwapChain3* previous, ID3D12CommandQueue* queue,
                                     uint32_t fg, uint32_t model) noexcept {
  if (!queue || !previous || carrier_output_rebind.window || fg > kDlssMfgEngine + 1
      || model >= ui::independent_fg_panel::kDlssMfgModels.size() || (model && fg != kDlssMfgEngine + 1)) return false;
  const auto frame = bridge::ReadSourceIdentity();
  if (!frame || !frame->display_epoch) return false;
  CarrierOutputRebind candidate;
  candidate.window = reinterpret_cast<HWND>(static_cast<uintptr_t>(frame->output_window));
  candidate.generation = frame->generation;
  candidate.epoch = frame->display_epoch;
  if (!candidate.Current()) return false;
  const auto intent = ReadFgRouteIntent();
  // A pending admission trial and a legacy route have their own fallback
  // contract. Do not convert either one into an explicit model request.
  if (intent.pending_algorithm || intent.legacy_xefg_streamline
      || (intent.ImplicitXeSS() && fg == kDlssMfgEngine + 1 && model == 1
          && dlss_mfg_startup.load(std::memory_order_acquire).model == 1)) return false;
  if (fg && (fg != independent_dxgi_backend.load(std::memory_order_acquire) + 1
             || (fg == kDlssMfgEngine + 1 && model != dlss_mfg_model.load(std::memory_order_acquire)))) return false;
  renodx::utils::directx::NativeFromReShadeProxy(&queue);
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (!queue || FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) || FAILED(device->GetDeviceRemovedReason())) return false;
  candidate.device = device.Get();
  candidate.queue = renodx::utils::directx::NativeIdentity(queue);
  if (!candidate.queue || !candidate.Matches(previous)) return false;
  candidate.revision = intent.revision;
  candidate.fg = fg;
  candidate.choice = {model, dlss_mfg_multiplier.load(std::memory_order_acquire)};
  candidate.quality = independent_frayxel_quality.load(std::memory_order_acquire);
  if (model == ui::independent_fg_panel::kDlssMfgFrayxelModel
      && candidate.quality >= ui::independent_fg_panel::kFrayxelQualityNames.size()) return false;
  uint32_t old_engine = UINT32_MAX;
  UINT bytes = sizeof(old_engine);
  candidate.previous_mfg = previous->GetPrivateData(kIndependentFrontendEngine, &bytes, &old_engine) == S_OK
      && bytes == sizeof(old_engine) && InstalledMfgChoice(previous, old_engine).has_value();
  carrier_output_rebind = candidate;
  return true;
}

struct DxgiMfgCreation {
  std::shared_ptr<LegacyMfgWindow> legacy;
  std::shared_ptr<InitialXeSSAdmission> initial;
  const CarrierOutputRebind* rebind = nullptr;
};

inline void ConfigureNativePhysicalDiagnostics() noexcept {
  temporal_backend::native_physical_diagnostic_install.store(+[](IDXGISwapChain* chain) noexcept {
    try { return fg::xefg::internal::InstallSourcePresent(chain, fg::xefg::internal::SourcePresentTarget::SYSTEM_DXGI); }
    catch (...) { return false; }
  }, std::memory_order_release);
  temporal_backend::native_physical_diagnostic_draw.store(&ui::layer_view::DrawNativePhysical, std::memory_order_release);
  temporal_backend::native_physical_diagnostic_observer.store(&ui::layer_view::NATIVE_PHYSICAL_DX12_OBSERVER,
                                                             std::memory_order_release);
}

class NexusStreamlineSession final : public temporal_backend::standalone_xefg::streamline::Session,
                                     public std::enable_shared_from_this<NexusStreamlineSession>,
                                     public ngx_serial::Dx12CoreLease::Streamline {
 public:
  std::shared_ptr<InitialXeSSAdmission> initial_admission;

  NexusStreamlineSession(std::filesystem::path directory, bool native_inference, bool device_scoped, bool allow_game,
                         temporal_backend::dlss_mfg::WindowRead<temporal_backend::dlss_mfg::DynamicOptions> dynamic,
                         uint32_t startup_maximum, std::shared_ptr<LegacyMfgWindow> legacy)
      : directory_(std::move(directory)), native_inference_(native_inference),
        device_scoped_(device_scoped), allow_game_(allow_game), dynamic_source_(dynamic),
        requested_startup_maximum_(startup_maximum), legacy_(std::move(legacy)) {}

  static std::shared_ptr<NexusStreamlineSession> Acquire(const std::filesystem::path& directory,
      const temporal_backend::CreateWindowDx12& application, ID3D12CommandQueue* queue,
      bool native_inference, bool device_scoped, bool allow_game,
      temporal_backend::dlss_mfg::WindowRead<temporal_backend::dlss_mfg::DynamicOptions> dynamic,
      uint32_t startup_maximum = 0, std::shared_ptr<LegacyMfgWindow> legacy = {}) {
    bridge::StreamlineOutput target;
    if (queue && !HoldingRuntimeLock()) {
      if (device_scoped) {
        renodx::utils::directx::NativeFromReShadeProxy(&queue);
      }
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      if (queue && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device)))) {
        // A delayed VFG read may now be complete. Close uses runtime_mutex
        // itself and must not be initiated from device destruction.
        if (!shutting_down.load(std::memory_order_acquire) && hooks_enabled.load(std::memory_order_acquire)) {
          temporal_backend::standalone_vfg::Window::TryRetireStreamline(device.Get());
        }
        if (device_scoped) {
          const bool carrier = bridge::IsCarrierProcess();
          if (carrier) {
            // VFG may create another queue for its own writer. Match the
            // original application queue and the writer's actual device.
            const auto frame = bridge::ReadSourceIdentity();
            if (frame && !frame->visible && !frame->editing && frame->publisher_thread == GetCurrentThreadId()
                && frame->output_window == reinterpret_cast<uintptr_t>(application.window)) {
              target = {.window = application.window, .queue = renodx::utils::directx::NativeIdentity(application.queue),
                        .device = device.Get(), .generation = frame->generation, .epoch = frame->display_epoch};
            }
          }
          const auto matches = [&](const NexusStreamlineSession* session) {
            return session && session->physical_device_ == device.Get()
                && directory == session->directory_ && allow_game == session->allow_game_ && dynamic == session->dynamic_source_
                && startup_maximum == session->requested_startup_maximum_ && legacy == session->legacy_;
          };
          auto& transfer = carrier_output_rebind;
          if (auto* reserved = transfer.reserved) {
            if (transfer.attempted && transfer.Current() && CurrentFgRouteRevision(transfer.revision)
                && target == transfer.Target() && target.Replaces(reserved->carrier_output_)
                && native_inference == (transfer.choice.model == 0) && reserved->reserved_for_carrier_
                && SUCCEEDED(device->GetDeviceRemovedReason()) && matches(reserved)) {
              // Only the drained provider changes. Recreate keeps the same
              // private SL host, NGX core and device through the handoff.
              transfer.reserved = nullptr;
              reserved->reserved_for_carrier_ = false;
              reserved->native_inference_ = native_inference;
              reserved->carrier_output_ = target;
              return std::static_pointer_cast<NexusStreamlineSession>(std::move(reserved->keep_alive_));
            }
            ReleaseCarrierReservation();
          }
          const auto reopen = [&](const NexusStreamlineSession* session) {
            return matches(session) && session->can_reopen_ && native_inference == session->native_inference_
                && (!carrier || (target.queue && target == session->carrier_output_));
          };
          if (auto pending = Reclaim<NexusStreamlineSession>([&](const auto* session) {
                return session->deferred_reuse_ && reopen(session);
              })) {
            pending->deferred_reuse_ = false;
            return pending;
          }
          std::lock_guard lock(idle_mutex_);
          if (reopen(idle_)) {
            return std::static_pointer_cast<NexusStreamlineSession>(std::move(std::exchange(idle_, nullptr)->keep_alive_));
          }
        }
      }
    }
    auto session = std::make_shared<NexusStreamlineSession>(directory, native_inference, device_scoped, allow_game,
                                                            dynamic, startup_maximum, std::move(legacy));
    session->carrier_output_ = target;
    return session;
  }

  static void ReleaseCarrierReservation() noexcept {
    auto* reserved = std::exchange(carrier_output_rebind.reserved, nullptr);
    if (!reserved) return;
    // Recheck leases if the next factory did not consume the reservation.
    // No SDK call is made under idle_mutex_ or runtime_mutex.
    auto held = std::move(reserved->keep_alive_);
    if (FAILED(held->Close())) Log(reshade::log::level::error, "Carrier Streamline reservation retirement failed");
  }

  static void EndDevice(ID3D12Device* device) noexcept {
    if (!device || HoldingRuntimeLock()) return;
    std::shared_ptr<Session> retired;
    {
      std::lock_guard lock(idle_mutex_);
      if (!idle_ || (idle_->physical_device_ != device && !idle_->host.UsesNgxDevice(device))) return;
      retired = std::move(std::exchange(idle_, nullptr)->keep_alive_);
    }
    if (FAILED(retired->Session::Close())) Log(reshade::log::level::error, "Streamline device shutdown failed");
  }

  HRESULT Create(IDXGIFactory2* factory, IUnknown* queue, HWND window, const DXGI_SWAP_CHAIN_DESC1* description,
                 const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* restrict_output,
                 IDXGISwapChain1** output) noexcept override {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    if (!hooks_enabled.load(std::memory_order_acquire) || HoldingRuntimeLock()) return DXGI_ERROR_UNSUPPORTED;
    try {
      // Upgrade the physical factory only. ReShade still owns its application
      // interfaces and the game continues to present to the Nexus front end.
      renodx::utils::directx::NativeFromReShadeProxy(&queue);
      renodx::utils::directx::NativeFromReShadeProxy(&factory);
      Microsoft::WRL::ComPtr<ID3D12CommandQueue> display;
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      if (queue == nullptr || FAILED(queue->QueryInterface(IID_PPV_ARGS(&display)))
          || FAILED(display->GetDevice(IID_PPV_ARGS(&device)))) return DXGI_ERROR_UNSUPPORTED;
      temporal_backend::nvidia_unlock::ObserveAdapter(device->GetAdapterLuid());
      const bool creating = !host.Initialized();
#if defined(NR_NEXUS_DEV_CONTROL)
      if (bridge::IsCarrierProcess()) {
        host.SetCarrierTiming(+[](const char* stage, uint64_t begin, uint64_t end, int32_t result) noexcept {
          GuardHook([&] {
            std::ostringstream line;
            line << "Carrier Streamline timing stage=" << stage << " begin_qpc=" << begin
                 << " end_qpc=" << end << " result=" << result;
            Log(reshade::log::level::info, line.str());
          });
        });
        Log(reshade::log::level::info, creating ? "Carrier Streamline start=cold" : "Carrier Streamline start=recreate");
      }
#endif
      std::shared_ptr<temporal_backend::sl_game::Bindings> game;
      if (creating && allow_game_) {
        game = std::make_shared<temporal_backend::sl_game::Bindings>(directory_);
        game->ResolvePlugins(&StreamlineFeatureLookupSeh);
      }
      Microsoft::WRL::ComPtr<ID3D12Device> recording;
      // All inference models initialize the same NGX core. A second device
      // face here lets private slShutdown invalidate the game's live handles.
      if (game ? game->images[temporal_backend::sl_game::COMMON]
               : temporal_backend::sl_game::Lookup(temporal_backend::sl_game::COMMON)) {
        // ReShade D3D12Device registers the live application view on its
        // physical device. Confirm the association on this queue, not by GPU LUID.
        static constexpr GUID proxy_id{0x2523aff4, 0x978b, 0x4939, {0xba, 0x16, 0x8e, 0xe8, 0x76, 0xa4, 0xcb, 0x2a}};
        ID3D12Device* view = nullptr;
        UINT bytes = sizeof(view);
        if (device->GetPrivateData(proxy_id, &bytes, &view) == S_OK && bytes == sizeof(view) && view != nullptr) {
          auto* actual = view;
          if (renodx::utils::directx::NativeFromReShadeProxy(&actual) && actual == device.Get()) recording = view;
        }
      }
      if (creating) {
        host.BindOwner(weak_from_this().lock());
        physical_device_ = device.Get();
        if (!recording) {
          auto prior = native_dlaa::SessionDx12::OwnedRecordingDevice(renodx::utils::directx::NativeIdentity(device.Get()));
          if (prior && prior.Get() != device.Get()) recording = std::move(prior);
        }
      } else if (host.RecordingDevice() != device.Get()) {
        recording = host.RecordingDevice();
      } else {
        recording.Reset();
      }
      if (!provider.Initialize(recording ? recording.Get() : device.Get(), +[](IUnknown* object) noexcept -> const void* {
               return renodx::utils::directx::NativeIdentity(object);
             }, native_inference_)) return DXGI_ERROR_UNSUPPORTED;
#if defined(NR_NEXUS_DEV_CONTROL)
      provider.capturing = &dlss_mfg_phase_probe::Capturing;
      provider.phase_probe = +[](uint64_t epoch, uint64_t sequence, uint32_t count, uint32_t index,
                                  ID3D12GraphicsCommandList* list, ID3D12Resource* base, ID3D12Resource* output) noexcept {
        // Private SL NGX callbacks return before the normal game's state-hook
        // setup. Arm the existing recording observers on the actual evaluator
        // face before issuing any DEV readback copies.
        try {
          auto* native = static_cast<ID3D12GraphicsCommandList*>(native_game_frayxel::NativeFace(list));
          if (!native || !queue_tracking_active.load(std::memory_order_acquire)
              || !InstallCommandListStateHooks(native) || !InstallNativeCmdReset(native)
              || (*reinterpret_cast<void***>(native))[kNativeCmdCloseSlot]
                  != phase_probe_native_close_target.load(std::memory_order_acquire)) {
            dlss_mfg_phase_probe::Decline("recording_hooks_unavailable");
            return;
          }
          dlss_mfg_phase_probe::Record(epoch, sequence, count, index, native,
              static_cast<ID3D12Resource*>(native_game_frayxel::NativeFace(base)),
              static_cast<ID3D12Resource*>(native_game_frayxel::NativeFace(output)));
        } catch (...) {
          dlss_mfg_phase_probe::Decline("recording_hook_failed");
        }
      };
#endif
      if (dynamic_source_) {
        const auto& profile = StreamlineStartupProfile();
        const bool overridden = profile.mfg.HasOverride();
        SetDynamicControl(dynamic_source_, overridden);
        SetImplicitRateReader(legacy_ ? nullptr : &ImplicitMfgRate, legacy_ ? nullptr : &ImplicitDynamicMfgRate);
        host.SetReflexLimitSource(FixedLimit(),
            profile.vsync.status == 0 && profile.vsync.value == driver_game_settings::kVsyncApp,
            overridden ? nullptr : dynamic_source_);
      }
      Microsoft::WRL::ComPtr<IDXGISwapChain1> proxy;
      {
        // SL creates its own presentation queue on the recording device.
        // DXGI must retain the physical queue across Present, not a wrapper.
        temporal_dxgi::InternalCreationScope creation(restrict_output, recording ? +[](IUnknown* value) noexcept {
          const bool mapped = renodx::utils::directx::NativeFromReShadeProxy(&value);
#if defined(NR_NEXUS_DEV_CONTROL)
          if (mapped) Log(reshade::log::level::info, "DLSS MFG: bound physical presentation queue");
#else
          (void)mapped;
#endif
          return value;
        } : nullptr, +[](void* context, IDXGISwapChain* chain, IUnknown* queue) noexcept {
          Microsoft::WRL::ComPtr<IDXGISwapChain4> native;
          Microsoft::WRL::ComPtr<ID3D12CommandQueue> physical_queue;
          if (chain && queue && SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&native)))
              && SUCCEEDED(queue->QueryInterface(IID_PPV_ARGS(&physical_queue)))) {
#if defined(NR_NEXUS_DEV_CONTROL)
            // A physical SDK writer can expose different wrapper devices for
            // its queue and swapchain. Capture the actual faces once per attachment.
            Microsoft::WRL::ComPtr<ID3D12Device> queue_owner, chain_owner;
            physical_queue->GetDevice(IID_PPV_ARGS(&queue_owner));
            native->GetDevice(IID_PPV_ARGS(&chain_owner));
            std::ostringstream diagnostic;
            diagnostic << "Layer View physical D3D12 faces: queue_device=" << queue_owner.Get()
                       << " chain_device=" << chain_owner.Get()
                       << " queue_native=" << temporal_backend::NativeFace(queue_owner.Get())
                       << " chain_native=" << temporal_backend::NativeFace(chain_owner.Get());
            Log(reshade::log::level::info, diagnostic.str());
#endif
            if (const auto observer = temporal_backend::native_physical_diagnostic_observer.load(std::memory_order_acquire)) {
              auto* output = static_cast<std::shared_ptr<void>*>(context);
              *output = observer->attach(native.Get(), physical_queue.Get());
            }
          }
        }, &physical_diagnostic_);
        sl::PFun_LogMessageCallback* report = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
        report = +[](sl::LogType level, const char* message) {
          if (message == nullptr) return;
          static std::atomic_uint32_t info{0}, problems{0};
          const bool detail = level == sl::LogType::eInfo;
          if ((detail ? info : problems).fetch_add(1, std::memory_order_relaxed) >= 128) return;
          Log(detail ? reshade::log::level::info : reshade::log::level::warning,
              std::string("Streamline output: ") + message);
        };
        if (creating) SetFailureLogger(report);
#endif
        // The Vulkan bridge may stay on SL's selector even after a successful
        // Reflex Sync call. Supply its startup maximum without a second limiter.
        const auto maximum = creating && requested_startup_maximum_
            ? driver_game_settings::StreamlineStartupScope::Request(
                  StreamlineStartupProfile(), FixedLimit()().has_value(), requested_startup_maximum_) : 0u;
        const auto initial = initial_admission;
        if (creating) {
          temporal_backend::nvidia_unlock::Initialize();
          temporal_backend::nvidia_unlock::FlushLog();
        }
        // SL initializes the shared NGX core once. Include the bundled SR
        // runtime even when the first user is FG and SR is enabled later.
        const auto result = !creating
            ? host.Recreate(factory, queue, window, description, fullscreen, restrict_output, &proxy)
            : host.Create(directory_, factory, queue, window, description, fullscreen, restrict_output, &proxy,
                  report, std::move(game), recording.Get(), allow_game_ ? &fg::native_options::PrepareOutputReflex : nullptr,
                  directory_.parent_path(), maximum,
                  &fg::native_options::PrepareStreamlineSettings, initial.get());
        if (initial && initial->excluded == InitialXeSSAdmission::Reason::NONE) {
          initial_admission.reset();
        }
        if (FAILED(result)) {
#if defined(NR_NEXUS_DEV_CONTROL)
          Log(reshade::log::level::warning, std::string("Streamline output creation failed at ")
              + host.LastStage() + " sl=" + std::to_string(static_cast<int>(host.LastResult()))
              + " hr=" + std::to_string(static_cast<int>(result)));
#endif
          return result;
        }
      }
      if (dynamic_source_) fg::native_options::PrepareDynamicMfgLimit();
      // slSetD3DDevice loads the NGX core. No feature has been enabled yet.
      // Publish the chain only if the existing NGX interception can route
      // Create, Evaluate and Release for this exact module.
      const auto module = GetModuleHandleW(L"_nvngx.dll");
      if (module == nullptr) return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
      std::wstring path(32768, L'\0');
      const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
      if (length == 0 || length >= path.size()) return E_FAIL;
      path.resize(length);
      {
        RuntimeLock lock(runtime_mutex);
        if (shutting_down.load(std::memory_order_acquire) || !hooks_enabled.load(std::memory_order_acquire)) return E_ABORT;
        SweepNgxSlots(kNgx12Slots);
        int slot = -1;
        if (FindNgxSlot(kNgx12Slots, module, &slot)) {
          if (slot < 0 || !TryHookNgxModule(module, slot, hooked_ngx_module == nullptr, path)) return E_NOINTERFACE;
          ngx_any_hooked.store(true, std::memory_order_relaxed);
        } else {
          const auto it = std::find(std::begin(ngx_slot_module), std::end(ngx_slot_module), module);
          if (it == std::end(ngx_slot_module)) return E_NOINTERFACE;
          slot = static_cast<int>(it - std::begin(ngx_slot_module));
        }
        const auto& real = ngx_slot_real[slot];
        if (real.create == nullptr || real.release == nullptr || real.evaluate == nullptr) return E_NOINTERFACE;
        provider.BindCoreSlot(slot);
      }
      *output = proxy.Detach();
      attached_ = true;
      if (carrier_output_.window != window || carrier_output_.device != device.Get()) carrier_output_ = {};
      return S_OK;
    } catch (...) {
      return E_FAIL;
    }
  }

  // runtime_mutex protects this lease. Private slShutdown tears down the
  // process NGX core, including DLSS handles still held by the game's SL.
  static bool NeedsGameCoreLocked() noexcept {
    return game_dlss_releases_in_flight != 0 || !create_contracts.empty();
  }

  static std::shared_ptr<Session> TakeRetiring() noexcept {
    if (!retiring_ || NeedsGameCoreLocked()) return {};
    return std::move(std::exchange(retiring_, nullptr)->keep_alive_);
  }

  HRESULT Close() noexcept override {
    if (!host.Initialized()) return Session::Close();
    const bool inputs_retired = TakeInputRetirement();
#if defined(NR_NEXUS_DEV_CONTROL)
    GuardHook([] {
      std::vector<submission::RecordingBlocker> blockers;
      const auto proof = TeardownProof(&blockers);
      Log(reshade::log::level::info, std::string("Streamline output close: NR teardown pending=")
          + (teardown_pending.load(std::memory_order_acquire) ? "1" : "0")
          + " proof=" + std::to_string(static_cast<uint32_t>(proof)));
      LogRecordedWorkBlockers("Streamline close", blockers);
    });
#endif
    const auto result = Disable();
    // A last-owner destructor cannot retry Close. Honor the NGX leases below
    // even when the SDK rejected pacing teardown.
    if (FAILED(result)) {
      Log(reshade::log::level::error, "Streamline output pacing retirement failed");
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    dlss_mfg_phase_probe::Shutdown();
#endif
    // Retaining NGX for a live game feature must not reserve the retired
    // window's input hook. A later writer may use a different presenter.
    physical_diagnostic_.reset();
    host.DetachOutput();
    // On a physical D3D12 game device the host may span many swapchains.
    // Its raw-device lease cannot keep the ReShade device wrapper alive.
    // Wrapped game SL sessions and private D3D11 bridges shut down below.
    const bool canceled = std::exchange(reserved_for_carrier_, false);
    const bool retry = std::exchange(deferred_reuse_, false);
    const bool reuse = !legacy_ && (attached_ || canceled || retry) && device_scoped_ && host.PrivateOnly() && !Unavailable();
    // Provider::Close clears its binding even if a callback is outstanding.
    // Inspect the actual NGX release before that reset, never after it.
    const bool carrier = bridge::IsCarrierProcess();
    if (!canceled && !retry && carrier) {
      can_reopen_ = inputs_retired && SUCCEEDED(result) && provider.BindingRetired() && !initial_admission;
    }
    auto& transfer = carrier_output_rebind;
    const bool offer = reuse && carrier && can_reopen_ && !canceled && transfer.previous_mfg && !transfer.attempted
        && transfer.fg == kDlssMfgEngine + 1 && !host.ColorOnlyRejected()
        && transfer.Target().Replaces(carrier_output_) && !transfer.reserved && transfer.Current()
        && host.UsesNgxDevice(transfer.device) && SUCCEEDED(transfer.device->GetDeviceRemovedReason());
#if defined(NR_NEXUS_DEV_CONTROL)
    if (carrier) {
      GuardHook([&] {
        std::ostringstream line;
        line << "Carrier Streamline retirement inputs_retired=" << inputs_retired
             << " provider_released=" << provider.BindingRetired() << " disable_hr=" << result
             << " can_reopen=" << can_reopen_ << " offer=" << offer << " canceled=" << canceled;
        Log(reshade::log::level::info, line.str());
      });
    }
#endif
    if (reuse && !retry) {
      provider.Close();
      attached_ = false;
    }
    std::unique_lock source_admission(dx12_source_create_admission, std::defer_lock);
    std::optional<ngx_serial::PresentTurn> close_turn;
    if (reuse && ngx12_call_depth == 0 && ngx_serial::depth == 0 && source_admission.try_lock()) {
      close_turn.emplace(true, std::chrono::milliseconds{0});
    }
    bool early_close = false;
    {
      RuntimeTryLock lock(runtime_mutex);
      if (!lock.owns_lock()) {
        // An existing runtime callback may itself be between entering the
        // create hook and taking source admission. Never wait in that order.
        close_turn.reset();
        if (source_admission.owns_lock()) source_admission.unlock();
        lock.lock();
      }
      const bool nr_drain = teardown_pending.load(std::memory_order_acquire) || teardown_owned.load(std::memory_order_acquire);
      const bool nr_core_in_use = parameter_runtime_via_core.load() || std::ranges::any_of(retired_nr_features,
          [](const RetiredNrFeature& feature) { return feature.via_core; });
      const bool nr_lease = nr_drain && nr_core_in_use;
      // An unused private core must shut down with its drained output, not
      // from ReShade's D3D12 device destructor. Keep reuse only while an
      // existing NGX consumer still needs the initialized core.
      early_close = reuse && !nr_drain && close_turn && close_turn->owns()
          && !nr_core_in_use && !NeedsGameCoreLocked();
      // A replayable NR list may still lease the core. A transfer keeps
      // that same core alive without claiming NR retirement or shutting SL
      // down. An unconsumed transfer rechecks the ordinary leases in Close.
      if (offer && !teardown_owned.load(std::memory_order_acquire) && !NeedsGameCoreLocked() && !retiring_) {
        keep_alive_ = weak_from_this().lock();
        if (!keep_alive_) return E_UNEXPECTED;
        transfer.reserved = this;
        reserved_for_carrier_ = true;
        return S_OK;
      }
      if (reuse && !nr_drain && !early_close) {
        std::lock_guard idle_lock(idle_mutex_);
        keep_alive_ = weak_from_this().lock();
        if (!keep_alive_) return E_UNEXPECTED;
        idle_ = this;
        return S_OK;
      }
      if (nr_lease || NeedsGameCoreLocked()) {
        // Host::Create already enforces a single live private SL instance.
        keep_alive_ = weak_from_this().lock();
        if (!keep_alive_) return E_UNEXPECTED;
        retiring_ = this;
        Log(reshade::log::level::info, "Streamline output retired; retaining NGX until NR and game DLSS release their core features");
        return result;
      }
    }
    // A retained caller may retry the outstanding SDK operations. The final
    // Host destructor remains responsible for unleased, abandoned instances.
    if (FAILED(result)) return result;
    if (!early_close) {
      close_turn.reset();
      if (source_admission.owns_lock()) source_admission.unlock();
    }
    deferred_reuse_ = reuse;
    const auto closed = Session::Close();
    if (initial_admission) {
      initial_admission->ObserveShutdown(closed);
    }
    if (early_close) {
      close_turn.reset();
      source_admission.unlock();
      Log(SUCCEEDED(closed) ? reshade::log::level::info : reshade::log::level::error,
          SUCCEEDED(closed) ? "Private Streamline output retired"
                            : "Private Streamline shutdown failed at output retirement");
    }
    return closed;
  }

  HRESULT Present(IDXGISwapChain4* chain, UINT interval, UINT flags,
                  const temporal_backend::standalone_xefg::streamline::Inputs* inputs,
                  std::span<ID3D12Resource* const> images,
                  temporal_backend::standalone_xefg::streamline::Submission* submission) noexcept override {
    // Streamline records internal copies to its swap-chain buffers. They
    // consume the game frame; they are not new game-side color producers.
    const InjectedCommandScope injected;
    return Session::Present(chain, interval, flags, inputs, images, submission);
  }

 private:
  // The unresolved lease must never invoke driver shutdown from DLL detach.
  // ReShade can destroy another device while NR holds runtime_mutex inside CreateFeature.
  // Only the idle slot is shared here; no SDK calls run under this lock.
  inline static std::mutex idle_mutex_;
  inline static NexusStreamlineSession* idle_ = nullptr;
  inline static NexusStreamlineSession* retiring_ = nullptr;
  std::shared_ptr<Session> keep_alive_;
  const std::filesystem::path directory_;
  bool native_inference_;
  const bool device_scoped_;
  const bool allow_game_;
  const temporal_backend::dlss_mfg::WindowRead<temporal_backend::dlss_mfg::DynamicOptions> dynamic_source_;
  temporal_backend::dlss_mfg::WindowRead<std::optional<uint32_t>> FixedLimit() const noexcept {
    using Reader = temporal_backend::dlss_mfg::WindowRead<std::optional<uint32_t>>;
    return legacy_ ? Reader{&LegacyMfgWindow::Limit, legacy_.get()} : Reader{&ReadStreamlineReflexLimit};
  }
  const uint32_t requested_startup_maximum_;
  const std::shared_ptr<LegacyMfgWindow> legacy_;
  // The queue exposes the physical device even when NGX was initialized
  // on a ReShade interface. Retain the original face across Recreate.
  ID3D12Device* physical_device_ = nullptr;
  std::shared_ptr<void> physical_diagnostic_;
  bool attached_ = false, deferred_reuse_ = false;
  bridge::StreamlineOutput carrier_output_;
  bool can_reopen_ = true, reserved_for_carrier_ = false;
};

inline bool EndCarrierOutputRebind(IDXGISwapChain3* created) noexcept {
  auto& transfer = carrier_output_rebind;
  if (!transfer.window) return false;
  NexusStreamlineSession::ReleaseCarrierReservation();
  const auto candidate = std::exchange(transfer, {});
  if (!candidate.attempted || !candidate.Current() || !candidate.Matches(created)
      || !candidate.installed || renodx::utils::directx::NativeIdentity(created) != candidate.installed) return false;
  uint32_t engine = UINT32_MAX;
  UINT bytes = sizeof(engine);
  const auto hr = created->GetPrivateData(kIndependentFrontendEngine, &bytes, &engine);
  if (!candidate.fg) return hr == DXGI_ERROR_NOT_FOUND;
  if (hr != S_OK || bytes != sizeof(engine) || engine != candidate.fg - 1) return false;
  if (engine == kDlssMfgEngine) {
    const auto installed = InstalledMfgChoice(created, engine);
    if (!installed || installed->model != candidate.choice.model) return false;
    if (installed->model == ui::independent_fg_panel::kDlssMfgFrayxelModel) {
      frayxel_startup_quality.store(candidate.quality, std::memory_order_release);
    }
    dlss_mfg_startup.store(*installed, std::memory_order_release);
  }
  independent_fg_startup_engine.store(engine, std::memory_order_release);
  return true;
}

inline void FinishStreamlineGameRelease(bool released) noexcept {
  std::shared_ptr<temporal_backend::standalone_xefg::streamline::Session> retiring;
  {
    RuntimeLock lock(runtime_mutex);
    --game_dlss_releases_in_flight;
    if (!released || teardown_pending.load(std::memory_order_acquire)
        || shutting_down.load(std::memory_order_acquire)) return;
    retiring = NexusStreamlineSession::TakeRetiring();
  }
  if (retiring) {
    const auto result = retiring->Session::Close();
    Log(SUCCEEDED(result) ? reshade::log::level::info : reshade::log::level::error,
        SUCCEEDED(result) ? "Streamline output retired after game DLSS" : "Streamline shutdown failed after game DLSS");
  }
}

struct VulkanMfgBindings {
  std::shared_ptr<temporal_backend::standalone_xefg::streamline::Session::OutputEvidence> evidence;
  void* resolve_context = nullptr;
  std::optional<uint32_t>* installed_model = nullptr;
};

template <bool DeviceScoped, temporal_backend::standalone_xefg_present::ResolveInputs Resolve = &ResolveStandaloneXeFGInputs,
          bool VulkanBridge = false>
inline temporal_backend::WindowResult CreateStandaloneDlssMfg(
    const temporal_backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
  using namespace temporal_backend;
  if (info == nullptr || owner == nullptr || output == nullptr || !info->library_path || !info->queue) {
    return WindowResult::INVALID_INPUT;
  }
  *owner = nullptr;
  *output = nullptr;
  try {
    if (!fg::PinRuntimeCallback()) return WindowResult::FAILED;
    ConfigureNativePhysicalDiagnostics();
    if constexpr (VulkanBridge) {
      // No application DXGI device event is required by this route. The
      // private Streamline factory still needs the same physical observer.
      Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
      if (info->factory) {
        info->factory->QueryInterface(IID_PPV_ARGS(&factory));
      }
      temporal_dxgi::EnsureFactoryObservation(factory.Get());
    }
    std::shared_ptr<standalone_xefg::Runtime> xefg;
    const bool tensor = standalone_xefg_tensor_core.load(std::memory_order_relaxed);
    DxgiMfgCreation creation;
    if constexpr (!VulkanBridge) {
      if (info->observer_context) creation = *static_cast<const DxgiMfgCreation*>(info->observer_context);
    }
    const auto& legacy = creation.legacy;
    const auto model = (legacy ? 1u : creation.rebind ? creation.rebind->choice.model
                                                    : dlss_mfg_startup.load(std::memory_order_acquire).model);
    const bool frayxel = model == ui::independent_fg_panel::kDlssMfgFrayxelModel;
    if (model == 1u) {
      if (fg::xefg::HasExternalReceiver(info->window)) return WindowResult::EXTERNAL_PENDING;
      if (fg::xefg::OwnsStream() || !RetryStandaloneXeFGRetirements()) return WindowResult::FAILED;
      const auto assets = std::filesystem::path(info->library_path).parent_path().lexically_normal().make_preferred();
      const standalone_xefg::RuntimePaths paths{
          .frame_generation = assets / INDEPENDENT_XEFG_DX12_DLL,
          .low_latency = assets / INDEPENDENT_XELL_DX12_DLL,
          .admit = &fg::xefg::AdmitStandaloneImages,
          .tensor_fatbin = (tensor ? assets / L"xefg_cuda_layers.fatbin" : std::filesystem::path{})};
      if (!fg::xefg::ReserveStandaloneImages(paths.frame_generation.c_str(), paths.low_latency.c_str())) {
        return WindowResult::FAILED;
      }
      // Load can fail before constructing a Runtime. Once admitted, the
      // last GPU slot, not the CPU window, owns the image reservation.
      const auto release = [](const auto*) noexcept { ReleaseRestoredStandaloneXeFGImages(); };
      std::unique_ptr<const standalone_xefg::RuntimePaths, decltype(release)> reservation(&paths, release);
      if (legacy) legacy->resources_created = true;
      xefg = standalone_xefg::Runtime::Load(paths, standalone_xefg::compatibility::MAX_INTERPOLATIONS);
      if (!xefg) return WindowResult::FAILED;
      xefg->release = +[](HMODULE, HMODULE, void*) noexcept { ReleaseRestoredStandaloneXeFGImages(); };
      reservation.release();
      if (legacy) legacy->sdk = xefg;
    }
    using namespace dlss_mfg;
    using DynamicReader = WindowRead<DynamicOptions>;
    using LimitReader = WindowRead<std::optional<uint32_t>>;
    auto session = NexusStreamlineSession::Acquire(info->library_path, *info, info->queue, !xefg && !frayxel, DeviceScoped, true,
        legacy ? DynamicReader{&LegacyMfgWindow::Dynamic, legacy.get()} : DynamicReader{&ReadDlssMfgDynamic},
        VulkanBridge ? dlss_mfg_dynamic_maximum.load(std::memory_order_relaxed) : 0u, legacy);
    if (legacy) legacy->session = session;
    if (creation.initial && xefg && !session->host.Initialized()) {
      creation.initial->sdk = xefg;
      creation.initial->session = session;
      creation.initial->model_maximum = XeFgModel::Capacity(*xefg);
      session->initial_admission = creation.initial;
    }
    session->EnableLiveMultiplier(true, {}, legacy ? LimitReader{&LegacyMfgWindow::Limit, legacy.get()} : LimitReader{&ReadStreamlineReflexLimit});
    VulkanMfgBindings bridge;
    if constexpr (VulkanBridge) {
      if (info->observer_context == nullptr) return WindowResult::INVALID_INPUT;
      bridge = *static_cast<const VulkanMfgBindings*>(info->observer_context);
    }
    // The installed writer owns the rate independently of the selected game-input adapter.
    const WindowRead<uint32_t> read_rate = legacy ? WindowRead<uint32_t>{&LegacyMfgWindow::Rate, legacy.get()}
        : WindowRead<uint32_t>{+[]() noexcept { return dlss_mfg_multiplier.load(std::memory_order_relaxed); }};
    const uint32_t installed_model = model;
    const auto quality = creation.rebind ? creation.rebind->quality : frayxel_startup_quality.load(std::memory_order_relaxed);
    auto window = std::make_unique<dlss_mfg::Window>(session, Resolve, read_rate() - 1, read_rate,
        std::move(bridge.evidence), bridge.resolve_context, std::move(xefg),
        +[](IUnknown* object) noexcept {
          renodx::utils::directx::NativeFromReShadeProxy(&object);
          return object;
        }, tensor, legacy, frayxel ? static_cast<int>(quality) : -1,
        WindowRead<bool>{+[]() noexcept { return independent_frayxel_hud_protection.load(std::memory_order_relaxed) != 0; }});
    if (legacy) legacy->window_created = true;
    auto native = *info;
    renodx::utils::directx::NativeFromReShadeProxy(&native.queue);
    const auto result = window->Initialize(native, {static_cast<const std::byte*>(kStandaloneSdkDepthShader.data),
        kStandaloneSdkDepthShader.size}, temporal_dxgi::internal_restrict_output, output);
    if (result == WindowResult::READY) {
      if constexpr (VulkanBridge) {
        if (bridge.installed_model) { *bridge.installed_model = installed_model; }
      }
      *owner = window.release();
    } else {
      Log(reshade::log::level::warning, std::string("DLSS MFG startup: ") + session->host.LastStage()
          + " result=" + std::to_string(static_cast<int>(session->host.LastResult()))
          + " maximum=" + std::to_string(session->host.MaximumInterpolations()));
    }
    return result;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

// Streamline makes its output waitable even for non-waitable games. The DX12
// frontend hides that flag and handle while preserving application resize flags.
inline HRESULT BindStreamlineApplicationLatency(IDXGISwapChain4* output) noexcept {
  auto* latency = static_cast<IDXGISwapChain2*>(output);
  return output->SetPrivateData(temporal_backend::XEFG_APPLICATION_LATENCY_CHAIN_DXGI, sizeof(latency), &latency);
}

inline constexpr auto kDlssMfgFunctions = temporal_backend::dlss_mfg::Functions(
    +[](const temporal_backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
      using namespace temporal_backend;
      const auto result = CreateStandaloneDlssMfg<true>(info, owner, output);
      if (result != WindowResult::READY) return result;
      if (SUCCEEDED(BindStreamlineApplicationLatency(*output))) return result;
      std::exchange(*output, nullptr)->Release();
      delete static_cast<dlss_mfg::Window*>(std::exchange(*owner, nullptr));
      return WindowResult::FAILED;
    });

inline temporal_backend::WindowResult PrepareStandaloneXeFGWindow(
    void* context, const temporal_backend::WindowFrameDx12* frame, temporal_backend::WindowReceiptDx12* receipt,
    temporal_backend::ApplicationFrameIdentityDxgi application) noexcept {
  using temporal_backend::WindowResult;
  using temporal_backend::standalone_xefg::SettingState;
  namespace adapter = temporal_backend::standalone_xefg_present;
  const auto settings = adapter::ApplySettings(context, RequestedStandaloneXeFGSettings(false, adapter::InitialSelection(context)));
  bool replaced_pending, bind_reflex;
  const auto result = adapter::Prepare(context, frame, receipt, &replaced_pending, application, &bind_reflex);
  if (bind_reflex) fg::native_reflex::target.Bind(context, &adapter::TransferReflexSleep, &adapter::TransferReflexMarker);
  // Keep the first Prepare after count invalidation visible. A steady
  // frame replaces the mirror once, with its own SDK status after Present.
  if (result != WindowResult::READY || replaced_pending || !settings.last_sdk_count_valid
      || settings.interpolation_state != SettingState::APPLIED
      || settings.xell_state != SettingState::APPLIED) {
    RememberStandaloneXeFGSettings(context);
  }
  return result;
}

inline temporal_backend::WindowResult CreateStandaloneXeFG(
    const temporal_backend::CreateWindowDx12* window, void** owner, IDXGISwapChain4** output,
    StandaloneXeFGHandoff handoff, bool initial) noexcept {
  using namespace temporal_backend;
  const bool managed_handoff = handoff == StandaloneXeFGHandoff::DX11 || handoff == StandaloneXeFGHandoff::DX12;
  const bool dx11 = handoff == StandaloneXeFGHandoff::DX11 || handoff == StandaloneXeFGHandoff::DX11_LEGACY;
  auto* const dx11_copy_order = (dx11 && standalone_xefg_dx11_copy_order.load(std::memory_order_relaxed)
                                    ? &bridge.xefg_copy_order : nullptr);
  if (window == nullptr || window->library_path == nullptr || window->description == nullptr) {
    return WindowResult::INVALID_INPUT;
  }
  if (dx11 && fg::xefg::HasExternalReceiver(window->window)) return WindowResult::EXTERNAL_PENDING;
  if (fg::xefg::OwnsStream()) return WindowResult::INVALID_INPUT;
  try {
    ConfigureNativePhysicalDiagnostics();
    const auto frame_generation_path = std::filesystem::path(window->library_path).lexically_normal().make_preferred();
    const auto latency_path = frame_generation_path.parent_path() / INDEPENDENT_XELL_DX12_DLL;
    if (!RetryStandaloneXeFGRetirements()) return WindowResult::FAILED;
    const auto create_paced_output = +[](IDXGIFactory2* factory, IUnknown* queue, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
                                         const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* restrict_output,
                                         IDXGISwapChain1** chain) noexcept {
      temporal_dxgi::InternalCreationScope creation(restrict_output);
      return factory->CreateSwapChainForHwnd(queue, hwnd, desc, fullscreen, restrict_output, chain);
    };
    temporal_dxgi::BindXeFGApplicationLatencyFn bind_application_latency = nullptr;
    const bool pace_output = standalone_xefg_present_pacing.load(std::memory_order_relaxed);
    const std::array rate_epochs{xefg_rate_edit_epochs[0].load(), xefg_rate_edit_epochs[1].load(), xefg_rate_edit_epochs[2].load()};
    const auto settings = RequestedStandaloneXeFGSettings(initial);
    if (pace_output || managed_handoff || settings.interpolations > 1) {
      // A downlevel companion forwards the Intel proxy's waitable to the game.
      std::shared_lock lock(client::modules.mutex);
      if (const auto& module = client::modules.current; module != nullptr) {
        bind_application_latency = reinterpret_cast<temporal_dxgi::BindXeFGApplicationLatencyFn>(
            GetProcAddress(module->image, temporal_dxgi::BIND_XEFG_APPLICATION_LATENCY));
      }
    }
    const bool tensor = standalone_xefg_tensor_core.load(std::memory_order_relaxed);
    standalone_xefg_present::Options options{
        .paths = {.frame_generation = frame_generation_path, .low_latency = latency_path,
                  .admit = &fg::xefg::AdmitStandaloneImages,
                  .report_failure = +[](const char* stage, int32_t status, HMODULE fg_image, HMODULE ll_image) noexcept {
                    GuardHook([&] {
                      const auto module_path = [](HMODULE image) {
                        if (image == nullptr) return std::string("unmapped");
                        std::vector<wchar_t> file(32768);
                        const auto size = GetModuleFileNameW(image, file.data(), static_cast<DWORD>(file.size()));
                        return size != 0 && size < file.size() ? std::filesystem::path(file.data()).string() : std::string("unavailable");
                      };
                      Log(reshade::log::level::warning, std::string("Independent XeFG runtime load ") + stage
                          + " status=" + std::to_string(status) + " XeFG=" + module_path(fg_image)
                          + " XeLL=" + module_path(ll_image));
                    });
                  },
                  .tensor_fatbin = (tensor ? frame_generation_path.parent_path() / L"xefg_cuda_layers.fatbin"
                                           : std::filesystem::path{})},
         .resolve = &ResolveStandaloneXeFGInputs, .retirement_failure = &RetainStandaloneXeFGRetirement,
         .context = window->window,
         .settings = settings,
         .device_identity = +[](IUnknown* device) noexcept -> const void* {
           return renodx::utils::directx::NativeIdentity(device);
         },
         .native_application_queue = +[](ID3D12CommandQueue* queue) noexcept {
           renodx::utils::directx::NativeFromReShadeProxy(&queue);
           return queue;
         },
         .device_depth_shader = {static_cast<const std::byte*>(kStandaloneSdkDepthShader.data),
                                 kStandaloneSdkDepthShader.size},
         .create_paced_output = (bind_application_latency != nullptr ? create_paced_output : nullptr),
         .restrict_output = temporal_dxgi::internal_restrict_output,
         .high_priority_display_queue = pace_output && standalone_xefg_high_priority_display_queue.load(std::memory_order_relaxed),
         .pace_output = pace_output,
         .select_base = (managed_handoff ? +[](void* context) noexcept {
           return standalone_xefg_present::SelectBase(context, RequestedStandaloneXeFGSettings(false, standalone_xefg_present::InitialSelection(context)));
          } : nullptr),
         .select_base_with_flags = (managed_handoff ? +[](void* context, UINT flags) noexcept {
           return standalone_xefg_present::SelectBase(context, RequestedStandaloneXeFGSettings(false, standalone_xefg_present::InitialSelection(context)), flags);
          } : nullptr),
         .observe_initialization = +[](const standalone_xefg::InitializationCapacity& capacity,
                                        xefg_swapchain_result_t result, bool replacing, void*) noexcept {
           GuardHook([&] {
             const auto value = [](const auto& field) { return field ? std::to_string(*field) : "unavailable"; };
             const auto level = (result < 0 ? reshade::log::level::warning : reshade::log::level::info);
#if defined(NR_NEXUS_DEV_CONTROL)
             std::string rejection;
             if (const auto& retained = capacity.retained_factory; replacing && retained.rejection != nullptr) {
               rejection = std::string(" retained_rejection=") + retained.rejection;
               if (retained.field != nullptr) {
                 rejection += std::string(" field=") + retained.field + " expected=" + std::to_string(retained.expected)
                     + " observed=" + std::to_string(retained.observed);
               }
             }
#endif
             Log(level, std::string(replacing ? "Independent XeFG replacement context" : "Independent XeFG initial context")
                 + " capacity (interpolated frames): requested=" + std::to_string(capacity.requested_interpolations)
                 + " images=" + std::string(standalone_xefg::compatibility::StateName(capacity.image_state))
                 + " device_max=" + value(capacity.device_max)
                 + " format_result=" + value(capacity.format_query_result)
                 + " format_max=" + value(capacity.format_max)
                 + " submitted_max=" + value(capacity.submitted_max)
                 + " swap_chain_result=" + value(capacity.swap_chain_result)
                 + " readback_result=" + value(capacity.readback_result)
                 + " initialized_max=" + value(capacity.initialized_max)
                 + " post_init_device_max=" + value(capacity.post_init_device_max)
                 + " applied=" + value(capacity.applied_interpolations)
                 + " result=" + std::to_string(result)
                 + " sdk_direct=" + (capacity.sdk_direct ? "1" : "0")
                 + " sdk_queue_relay=" + (capacity.sdk_queue_relay ? "1" : "0")
                 + (capacity.foreign_physical_receiver ? " output_admission=borrowed_external_xefg_receiver" : "")
                 + (replacing ? std::string(" retained_factory=") + capacity.retained_factory.stage
                          + " retained_factory_hr=" + value(capacity.retained_factory.factory_hr)
                          + " retained_transport_hr=" + value(capacity.retained_factory.transport_hr)
#if defined(NR_NEXUS_DEV_CONTROL)
                          + rejection
#endif
                      : ""));
           });
         },
         .bridge_copy_order = (bind_application_latency != nullptr ? dx11_copy_order : nullptr),
         .resize_buffers = {
             .begin = +[](void* context) noexcept {
               const auto result = standalone_xefg_present::BeginResizeChecked(context, true);
               RememberStandaloneXeFGSettings(context);
               return result;
             },
             .resize = &standalone_xefg_present::ResizeBuffers,
          },
          .output_change = {
              .set_color_space = &standalone_xefg_present::SetColorSpace,
          },
          .begin_window_change_dx11 = +[](void* context) noexcept {
            const auto result = standalone_xefg_present::BeginResizeChecked(context);
            RememberStandaloneXeFGSettings(context);
            return result;
          },
          .begin_explicit_resize_dx11 = +[](void* context) noexcept {
            const auto result = standalone_xefg_present::BeginResizeChecked(context, true, true);
            RememberStandaloneXeFGSettings(context);
            return result;
          },
          .managed_dx11_bridge = handoff == StandaloneXeFGHandoff::DX11,
          .external_receiver = dx11 ? &fg::xefg::HasExternalReceiver : nullptr,
          .read_output_fps = +[](void* window_context, temporal_backend::dynamic_fg::OutputLinkReference reference,
                                uint32_t applied_auto, const standalone_xefg_present::InitialRate* initial_rate) noexcept {
            const auto requested = RequestedStandaloneXeFGSettings(false, initial_rate);
            auto limit = standalone_xefg_present::SelectLinkedOutputLimit(requested.dynamic, requested.output_fps,
                requested.xell_minimum_interval_us != 0, reference, applied_auto);
            limit.fps = StandaloneDxgiOutputFps(standalone_xefg_frontend.load(std::memory_order_acquire),
                ui::independent_fg_panel::Owner::NEXUS_XEFG, static_cast<HWND>(window_context), limit.fps);
            return limit;
          },
          .tensor_acceleration = tensor,
          .native_interface = +[](IUnknown* object) noexcept {
            renodx::utils::directx::NativeFromReShadeProxy(&object);
            return object;
          },
          .live_multiplier = managed_handoff,
          .initial_rate = (initial ? std::optional(standalone_xefg_present::InitialRate{
              .epochs = rate_epochs, .interpolations = settings.interpolations, .dynamic = settings.dynamic}) : std::nullopt)};
    // Window vtables live in the companion; these concrete calls are owned
    // by this add-on and must remain valid while the application has a window.
    if (!fg::PinRuntimeCallback() || !fg::xefg::ReserveStandaloneImages(frame_generation_path.c_str(), latency_path.c_str())) {
      return WindowResult::FAILED;
    }
    std::optional<xefg_swapchain_result_t> initialization;
    bool retirement_deferred = false;
    HRESULT latency_result = S_OK;
    auto created = standalone_xefg_present::Create(window, options, owner, output, &initialization, &retirement_deferred);
    if (created == WindowResult::READY && dx11 && fg::xefg::HasExternalReceiver(window->window)) {
      // A legacy SDK path may return its own proxy without using our physical
      // factory. A matching external receiver still owns the target HWND.
      auto* const candidate = static_cast<standalone_xefg_present::Owner*>(*owner);
      candidate->retirement_scope = standalone_xefg_present::ClassifyExternalReadyRetirement(*candidate, window->window);
      std::exchange(*output, nullptr)->Release();
      retirement_deferred = !standalone_xefg_present::TryDestroy(std::exchange(*owner, nullptr));
      created = WindowResult::EXTERNAL_PENDING;
    }
    if (created == WindowResult::READY && bind_application_latency != nullptr) {
      const auto& staged_owner = *static_cast<standalone_xefg_present::Owner*>(*owner);
      if (const auto physical = (staged_owner.handoff != nullptr ? staged_owner.handoff->setup.retained_output
                                                               : staged_owner.window->RetainPhysicalOutput());
          physical != nullptr) {
        latency_result = bind_application_latency(*output, physical->Chain());
      }
      if (SUCCEEDED(latency_result) && !dx11 && managed_handoff && bridge::IsCarrierProcess()) {
        const bridge::ResolveCarrierLatency resolver = &standalone_xefg_present::CarrierLatency;
        latency_result = (*output)->SetPrivateData(bridge::XEFG_CARRIER_LATENCY_RESOLVER_DXGI, sizeof(resolver), &resolver);
      }
      if (FAILED(latency_result)) {
        std::exchange(*output, nullptr)->Release();
        retirement_deferred = !standalone_xefg_present::TryDestroy(std::exchange(*owner, nullptr));
        created = WindowResult::FAILED;
      }
    }
    if (created == WindowResult::READY) {
      if (dx11 && managed_handoff) {
        const XeFGPrepareWithIdentityDx11 prepare = &PrepareStandaloneXeFGWindow;
        (*output)->SetPrivateData(XEFG_PREPARE_WITH_IDENTITY_DX11, sizeof(prepare), &prepare);
      }
      // This resolver selects BACKBUFFER_UITEXTURE when a host UI layer is available.
      (*output)->SetPrivateData(HOST_GUI_COMPLETE_BASE_DXGI, sizeof(HOST_GUI_COMPLETE_BASE_DXGI_VERSION),
                                &HOST_GUI_COMPLETE_BASE_DXGI_VERSION);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (!dx11 && static_cast<standalone_xefg_present::Owner*>(*owner)->handoff != nullptr) {
        const standalone_xefg_output::ObserveFullscreenDx12 observe = +[](bool requested, HRESULT set_result,
                                                                          HRESULT query, BOOL actual) noexcept {
          GuardHook([&] {
            Log(reshade::log::level::info, std::string("Independent XeFG fullscreen requested=")
                + (requested ? "1" : "0") + " set_result=" + std::to_string(set_result)
                + " query_result=" + (FAILED(set_result) ? "unavailable" : std::to_string(query))
                + " actual=" + (query != S_OK ? "unavailable" : actual ? "1" : "0"));
          });
        };
        (*output)->SetPrivateData(standalone_xefg_output::OBSERVE_FULLSCREEN_DXGI, sizeof(observe), &observe);
      }
#endif
    } else {
      if (!retirement_deferred) ReleaseRestoredStandaloneXeFGImages();
      GuardHook([&] {
        if (FAILED(latency_result)) {
          Log(reshade::log::level::warning, "Independent XeFG application latency binding failed: " + std::to_string(latency_result));
        } else {
          Log(reshade::log::level::warning, "Independent XeFG initialization: "
              + (initialization ? "SDK result " + std::to_string(*initialization) : "SDK initialization was not reached"));
        }
      });
    }
    return created;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

template <StandaloneXeFGHandoff Handoff, bool Initial = false>
inline temporal_backend::WindowResult CreateStandaloneXeFGForOutput(
    const temporal_backend::CreateWindowDx12* window, void** owner, IDXGISwapChain4** output) noexcept {
  return CreateStandaloneXeFG(window, owner, output, Handoff, Initial);
}

inline constexpr temporal_backend::WindowFunctionsDx12 kStandaloneXeFGWindowFunctions{
    .create = &CreateStandaloneXeFGForOutput<StandaloneXeFGHandoff::NONE>,
    .prepare = +[](void* context, const temporal_backend::WindowFrameDx12* frame, temporal_backend::WindowReceiptDx12* receipt) noexcept {
      return PrepareStandaloneXeFGWindow(context, frame, receipt, {});
    },
    .disable = +[](void* context) noexcept {
      temporal_backend::standalone_xefg_present::Disable(context);
      RememberStandaloneXeFGSettings(context);
    },
    .observe_present = +[](void* context, HRESULT result) noexcept {
      temporal_backend::standalone_xefg_present::ObservePresent(context, result);
      RememberStandaloneXeFGSettings(context);
    },
    .begin_resize = +[](void* context) noexcept {
      temporal_backend::standalone_xefg_present::BeginResize(context);
      RememberStandaloneXeFGSettings(context);
    },
    .end_resize = &temporal_backend::standalone_xefg_present::EndResize,
    .query = &temporal_backend::standalone_xefg_present::Query,
    .destroy = +[](void* context) noexcept {
      fg::native_reflex::target.Unbind(context);
      fg::input::route.Detach(standalone_xefg_frontend.exchange(0, std::memory_order_acq_rel));
      // Failed retirement leaves the known SDK owner and its exact images
      // alive, without attempting to re-use that image for an external context.
      if (temporal_backend::standalone_xefg_present::TryDestroy(context)) {
        ReleaseRestoredStandaloneXeFGImages();
      }
    },
    .present = +[](void* context, UINT sync, UINT flags, temporal_backend::WindowReceiptDx12* receipt) noexcept {
      const auto result = temporal_backend::standalone_xefg_present::Present(context, sync, flags, receipt);
      if ((flags & DXGI_PRESENT_TEST) != 0) RememberStandaloneXeFGSettings(context);
      return result;
    }};

inline std::filesystem::path VfgSdkDirectory(const std::filesystem::path& assets) {
  constexpr wchar_t path_variable[] = L"NR_NEXUS_VFG_SDK_DIR";
  if (const auto size = GetEnvironmentVariableW(path_variable, nullptr, 0); size != 0) {
    std::wstring directory(size, L'\0');
    const auto length = GetEnvironmentVariableW(path_variable, directory.data(), size);
    if (length != 0 && length < size) {
      directory.resize(length);
      return directory;
    }
  }
  // Launchers can start a game without the environment of the requesting shell.
  if (const auto directory = ReadPresentRestoreRaw("NRIndependentVFGSdkDirectory"); directory && !directory->empty()) {
    return std::filesystem::path(std::u8string(directory->begin(), directory->end()));
  }
  return assets / L"nvidia-vfg";
}

struct VfgStreamlineCreate {
  std::filesystem::path directory;
  uint32_t startup_maximum = 0;
  std::shared_ptr<InitialXeSSAdmission> initial;
  // The DXGI frontend owns the writer. A Vulkan adapter can query its
  // confirmed output counters while retaining that frontend.
  temporal_backend::standalone_vfg::AsyncWindow* writer = nullptr;
};

inline temporal_backend::WindowResult CreateStandaloneVfg(const temporal_backend::CreateWindowDx12* info, void** owner,
                                                           IDXGISwapChain4** output, bool native_dx12) noexcept {
  using namespace temporal_backend;
  if (info == nullptr || owner == nullptr || output == nullptr || info->queue == nullptr
      || info->factory == nullptr || info->description == nullptr || info->window == nullptr
      || info->queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT || info->description->Stereo
      || info->description->SampleDesc.Count != 1
      || (info->description->Flags & (DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT)) != 0) {
    return WindowResult::INVALID_INPUT;
  }
  *owner = nullptr;
  *output = nullptr;
  try {
    // On a partial startup release the proxy and the writer's references
    // before closing SL. A fully initialized writer takes over both leases.
    struct PendingStreamline {
      std::shared_ptr<NexusStreamlineSession> session;
      ~PendingStreamline() {
        if (session && FAILED(session->Close())) Log(reshade::log::level::error, "VFG Streamline shutdown failed");
      }
    } pending;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> native;
    Microsoft::WRL::ComPtr<IDXGISwapChain4> chain;
    if (FAILED(info->factory->QueryInterface(IID_PPV_ARGS(&factory))) || !fg::PinRuntimeCallback()) return WindowResult::FAILED;
    temporal_dxgi::InternalCreationScope creation(temporal_dxgi::internal_restrict_output);
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> presentation_queue;
    if (SUCCEEDED(info->queue->GetDevice(IID_PPV_ARGS(&device))) && device->GetNodeCount() == 1) {
      auto desc = info->queue->GetDesc();
      desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
      device->CreateCommandQueue(&desc, IID_PPV_ARGS(&presentation_queue));
    }
    auto* output_queue = presentation_queue != nullptr ? presentation_queue.Get() : info->queue;
    auto* streamline = static_cast<VfgStreamlineCreate*>(info->observer_context);
    if (streamline != nullptr) {
      auto& session = pending.session;
      session = NexusStreamlineSession::Acquire(streamline->directory, *info, output_queue, false, native_dx12, true,
          &ReadDlssMfgDynamic, streamline->startup_maximum);
      if (streamline->initial && !session->host.Initialized()) {
        streamline->initial->session = session;
        streamline->initial->model_maximum = ui::independent_fg_panel::kMaxVfgMultiplier - 1;
        session->initial_admission = streamline->initial;
      }
      session->EnableLiveMultiplier(true, {}, &ReadStreamlineReflexLimit);
      const auto result = session->Create(factory.Get(), output_queue, info->window, info->description,
                                          info->fullscreen, temporal_dxgi::internal_restrict_output, &native);
      if (FAILED(result) || native == nullptr || FAILED(native.As(&chain))) {
        Log(reshade::log::level::warning, std::string("DLSS MFG VFG startup: ") + session->host.LastStage()
            + " result=" + std::to_string(static_cast<int>(session->host.LastResult())));
        return result == DXGI_ERROR_UNSUPPORTED ? WindowResult::INVALID_INPUT : WindowResult::FAILED;
      }
      DXGI_SWAP_CHAIN_DESC1 description{};
      if (FAILED(chain->GetDesc1(&description))) return WindowResult::FAILED;
      // Rate requests are checked by the live writer. A rejected initial
      // request can be corrected without recreating the application window.
      if (!session->Supports(description, info->color_space, 1)) return WindowResult::INVALID_INPUT;
      if (FAILED(session->host.PrepareColorOnly())
          || (native_dx12 && FAILED(BindStreamlineApplicationLatency(chain.Get())))) {
        return WindowResult::FAILED;
      }
    } else if (FAILED(factory->CreateSwapChainForHwnd(output_queue, info->window, info->description, info->fullscreen,
                   temporal_dxgi::internal_restrict_output, &native)) || FAILED(native.As(&chain))) {
      return WindowResult::FAILED;
    }
    if (FAILED(chain->SetPrivateData(NVIDIA_VFG_PHYSICAL_OUTPUT, sizeof(NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION),
                                     &NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION))) return WindowResult::FAILED;
    const auto settings = streamline != nullptr ? +[]() noexcept {
      return standalone_vfg::Settings{.enabled = temporal_callbacks_active.load(std::memory_order_acquire)
              && IndependentFgEnabledForEngine(kDlssMfgEngine),
          .model = independent_vfg_model.load(std::memory_order_relaxed),
          .inference_backend = independent_vfg_inference_backend.load(std::memory_order_relaxed),
          .flow_short_side = independent_vfg_flow_short_side.load(std::memory_order_relaxed),
          .multiplier = dlss_mfg_multiplier.load(std::memory_order_relaxed)};
    } : +[]() noexcept {
      return standalone_vfg::Settings{.enabled = temporal_callbacks_active.load(std::memory_order_acquire)
              && IndependentFgEnabledForEngine(kNvidiaVfgEngine),
          .model = independent_vfg_model.load(std::memory_order_relaxed),
          .inference_backend = independent_vfg_inference_backend.load(std::memory_order_relaxed),
          .flow_short_side = independent_vfg_flow_short_side.load(std::memory_order_relaxed),
          .multiplier = independent_vfg_multiplier.load(std::memory_order_relaxed),
          .output_fps = ConfiguredIndependentFgOutputFps(),
          .dynamic = {.enabled = independent_vfg_dynamic.load(std::memory_order_relaxed) != 0,
                      .maximum = independent_vfg_dynamic_maximum.load(std::memory_order_relaxed),
                      .target_fps = independent_fg_dynamic_target_fps.load(std::memory_order_relaxed),
                      .target_as_limit = independent_vfg_dynamic_target_limit.load(std::memory_order_relaxed) != 0}};
    };
    auto window = std::make_unique<standalone_vfg::AsyncWindow>(settings);
    auto* graphics_context_device = standalone_vfg::GraphicsContextCandidate(device.Get(), native_dx12, streamline != nullptr);
    if (graphics_context_device != nullptr) {
      renodx::utils::directx::NativeFromReShadeProxy(&graphics_context_device);
    }
    if (FAILED(window->Initialize(info->queue, output_queue, chain.Get(), info->color_space, info->library_path,
                                  nullptr, graphics_context_device, pending.session,
                                  +[](IUnknown* owner) noexcept -> const void* {
                                    return renodx::utils::directx::NativeIdentity(owner);
                                  }))) return WindowResult::FAILED;
    pending.session.reset();
    if (streamline != nullptr) {
      streamline->writer = window.get();
    }
    *output = chain.Detach();
    *owner = window.release();
    return WindowResult::READY;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

inline constexpr temporal_backend::WindowFunctionsDx12 kStandaloneVfgWindowFunctions{
    .create = +[](const temporal_backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
      return CreateStandaloneVfg(info, owner, output, false);
    },
    .prepare = +[](void* owner, const temporal_backend::WindowFrameDx12* frame,
                   temporal_backend::WindowReceiptDx12* receipt) noexcept {
      try {
        return static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->Prepare(*frame, receipt);
      } catch (...) {
        receipt->result = temporal_backend::WindowResult::FAILED;
        return receipt->result;
      }
    },
    .disable = +[](void* owner) noexcept { static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->Disable(); },
    .observe_present = +[](void*, HRESULT) noexcept {},
    .begin_resize = +[](void* owner) noexcept { static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->BeginResize(); },
    .end_resize = +[](void* owner, DXGI_COLOR_SPACE_TYPE space) noexcept {
      return static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->EndResize(space);
    },
    .query = +[](void* owner, temporal_backend::WindowStatusDx12* status) noexcept {
      static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->Query(status);
    },
    .destroy = +[](void* owner) noexcept { delete static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner); },
    .present = +[](void* owner, UINT sync, UINT flags, temporal_backend::WindowReceiptDx12* receipt) noexcept {
      return static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->Present(sync, flags, receipt);
    }};

// No preference is saved here. Exclude a private writer only on actual negative evidence;
// the chosen backend's normal initialization must still establish its own output.
inline uint32_t InitialDxgiEngine(const temporal_dxgi::FactoryRequest& request, const InitialXeSSAdmission* initial) {
  if (!initial) return independent_dxgi_backend.load(std::memory_order_relaxed);
  const auto selected = kDlssMfgEngine;
  const auto standalone = (initial->algorithm == fg_route_recommendation::Algorithm::VFG ? kNvidiaVfgEngine : 1u);
  if (initial->excluded != InitialXeSSAdmission::Reason::NONE || !initial->streamline_matches) return standalone;
  if (fg::input::route.FactorySource() == fg::input::Source::DLSS_G) return selected;
  if (initial->demand.software_auto || initial->demand.multiplier > 6) return standalone;
  using Host = temporal_backend::standalone_xefg::streamline::Host;
  if (!Host::AcceptsFormat(request.description->Format)
      && !(temporal_backend::NeedsHdrTransport(request.description->Format)
           && hdr_output::AllowsFgTransport(*request.description))) return standalone;
  LUID adapter_luid{};
  bool adapter_known = false;
  uint32_t vendor = 0;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  if (SUCCEEDED(request.device_or_queue->QueryInterface(IID_PPV_ARGS(&dxgi)))) {
    if (SUCCEEDED(dxgi->GetAdapter(&adapter)) && adapter) {
      DXGI_ADAPTER_DESC desc{};
      if (SUCCEEDED(adapter->GetDesc(&desc))) {
        adapter_luid = desc.AdapterLuid;
        vendor = desc.VendorId;
        adapter_known = true;
      }
    }
  } else if (request.factory && SUCCEEDED(request.device_or_queue->QueryInterface(IID_PPV_ARGS(&queue)))) {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    if (SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device))) && SUCCEEDED(request.factory->QueryInterface(IID_PPV_ARGS(&factory)))) {
      adapter_luid = device->GetAdapterLuid();
      if (SUCCEEDED(factory->EnumAdapterByLuid(adapter_luid, IID_PPV_ARGS(&adapter))) && adapter) {
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(adapter->GetDesc(&desc))) {
          vendor = desc.VendorId;
          adapter_known = true;
        }
      }
    }
  }
  if (adapter_known) {
    // DXGI's VendorId can be rewritten by third-party mods; the kernel adapter
    // object reports the real PCI vendor for this exact LUID.
    const auto ids = adapter_identity::QueryDeviceIds(adapter_luid);
    if (ids.valid) vendor = ids.vendor;
    if (vendor && vendor != 0x10de) return standalone;
  }
  std::shared_lock lock(temporal_backend::client::modules.mutex);
  if (const auto& module = temporal_backend::client::modules.current; module && !module->assets.empty()) {
    const auto dir = module->assets / L"streamline";
    for (auto name : {L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss_g.dll", L"sl.reflex.dll", L"sl.pcl.dll"}) {
      std::error_code ec;
      if (!std::filesystem::is_regular_file(dir / name, ec) && !ec) return standalone;
      if (ec == std::errc::no_such_file_or_directory) return standalone;
    }
  }
  return selected;
}

inline HRESULT CreateIndependentDxgiRoute(
    const temporal_dxgi::FactoryRequest* request, IDXGISwapChain4** output,
    const std::shared_ptr<LegacyMfgWindow>& legacy = {}, bool fallback = false,
    const std::shared_ptr<InitialXeSSAdmission>& initial = {}, const CarrierOutputRebind* rebind = nullptr) {
  using namespace temporal_backend;
  using Startup = temporal_dxgi::StartupOutcome;
  if (request == nullptr || output == nullptr || request->description == nullptr || request->window == nullptr
      || request->device_or_queue == nullptr || !temporal_callbacks_active.load(std::memory_order_acquire)
      || !hooks_enabled.load(std::memory_order_relaxed)) return S_FALSE;
  const auto engine = legacy ? (fallback ? 1u : kDlssMfgEngine)
      : rebind && rebind->fg ? rebind->fg - 1 : InitialDxgiEngine(*request, initial.get());
  if (initial && engine != kDlssMfgEngine && !initial->independent_matches) return S_FALSE;
  const bool independent = rebind ? (rebind->fg != 0) : legacy ? EffectiveIndependentFgEnabled() : IndependentFgEnabledForEngine(engine);
  const bool present_sr = video::CarrierSrRequested() && video::CanAttachPresentSr(request->window, *request->description);
  Microsoft::WRL::ComPtr<ID3D11Device> scene_device;
  const bool scene_sr = video::SceneSrStartupRequested()
      && SUCCEEDED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&scene_device)));
  const bool use_video = sr::video::Requested() || present_sr || scene_sr;
  const bool use_hdr = hdr::Requested() && !request->description->Stereo
      && !(request->description->Flags & (DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT));
  const bool direct_output = (use_video || use_hdr) && !independent;
  const bool dlss_mfg = independent && engine == kDlssMfgEngine;
  const auto dlss_model = legacy ? 1u : rebind ? rebind->choice.model : dlss_mfg_startup.load(std::memory_order_acquire).model;
  const bool native_dlss = dlss_mfg && dlss_model == 0;
  const bool use_vfg = independent && (engine == kNvidiaVfgEngine || (dlss_mfg && dlss_model == 2));
  const bool use_xefg = independent && engine == 1;
  const bool guided_mfg = native_dlss || (dlss_mfg && dlss_model == 1);
  const bool frayxel = dlss_mfg && dlss_model == ui::independent_fg_panel::kDlssMfgFrayxelModel;
  const bool guided = use_xefg || guided_mfg;
  const bool window_mfg = guided_mfg || frayxel;
  const bool game_mfg_route = dlss_mfg && !use_vfg && fg::input::route.FactorySource() == fg::input::Source::DLSS_G;
  const auto game_sl = (game_mfg_route || use_hdr ? sl_game::Lookup(sl_game::INTERPOSER) : nullptr);
  const auto report = [&](const char* outcome, const std::filesystem::path& provider = {}, const char* match = nullptr) {
    if (!guided && !dlss_mfg && !use_video && !use_hdr) return;
    GuardHook([&] {
      const auto& description = *request->description;
      std::ostringstream message;
      message << (dlss_mfg ? "DLSS MFG" : guided ? "Independent XeFG" : scene_sr ? "Scene Feed SR"
                  : present_sr ? "Present DLSS SR" : use_video ? "VSR" : "SDR to HDR")
              << " startup: window=" << request->window << ' '
              << description.Width << 'x' << description.Height << " format=" << description.Format
              << " outcome=" << outcome;
      if (match != nullptr) message << " provider=" << provider.string() << " match=" << match;
      Log(reshade::log::level::info, message.str());
    });
  };
  const auto decline = [&](Startup reason, const std::filesystem::path& provider = {}, const char* match = nullptr) {
    if (request->startup != nullptr) *request->startup = {.outcome = reason, .engine = engine};
    switch (reason) {
      case Startup::MISSING_COMPONENTS: report("missing_components"); break;
      case Startup::UNSUPPORTED: report("unsupported"); break;
      case Startup::FAILED: report("failed"); break;
      case Startup::EXTERNAL_PENDING: report("external_path_pending", provider, match); break;
      case Startup::NOT_REQUESTED: report("not_requested"); break;
      case Startup::GAME_DLSS_MFG: report("game_streamline_owner"); break;
      default: break;
    }
    return S_FALSE;
  };
  using RetirementScope = standalone_xefg_present::RetirementScope;
  const auto route_retirement = [&](RetirementScope scope, WindowResult result = WindowResult::FAILED) {
    const auto route = standalone_xefg_present::RetirementFactoryResult(scope, result);
    if (route == S_FALSE) {
      return decline(Startup::EXTERNAL_PENDING, L"libxess_fg.dll",
                     scope == RetirementScope::SDK_ONLY ? "external_xefg_receiver_sdk_retiring" : "external_xefg_receiver");
    }
    return route;
  };
  try {
    if (const auto route = route_retirement(RecheckStandaloneXeFGWindowRetirement(request->window)); route != S_OK) return route;
    if (!independent && !direct_output) return decline(Startup::NOT_REQUESTED);
    if (independent && !AllowsFgInput(fg::input::route.FactorySource())) return decline(Startup::UNSUPPORTED);
    if (dlss_mfg && !use_vfg && !window_mfg) return decline(Startup::UNSUPPORTED);
    if (window_mfg && independent_fg_startup_engine.load(std::memory_order_acquire) == kDlssMfgEngine
        && fg::input::route.FactorySource() == fg::input::Source::DLSS_G) {
      const auto& sync = StreamlineStartupProfile().vsync;
      fg::native_options::ConfigureGameMfg(+[](IDXGISwapChain* chain) noexcept -> std::optional<uint32_t> {
        temporal_dxgi::StartupReceipt receipt;
        UINT size = sizeof(receipt);
        if (!chain || FAILED(chain->GetPrivateData(temporal_dxgi::INDEPENDENT_STARTUP_INFO, &size, &receipt))
            || size != sizeof(receipt) || receipt.outcome != Startup::GAME_DLSS_MFG) return std::nullopt;
        if (!IndependentFgEnabledForEngine(kDlssMfgEngine)) return 0u;
        const auto installed = dlss_mfg_startup.load(std::memory_order_acquire);
        return (installed.model == 0 || installed.model == ui::independent_fg_panel::kDlssMfgFrayxelModel
                    || native_game_xefg::capacity.load(std::memory_order_acquire) == native_game_xefg::kLiveCapacity)
            ? dlss_mfg_multiplier.load(std::memory_order_relaxed) : installed.multiplier;
      }, +[](IDXGISwapChain* chain, const output_framerate::OutputIdentity& output,
              fg::native_options::GameMfgPresentPhase phase) noexcept -> std::optional<uint32_t> {
        if (!chain || !output_framerate::IsCurrentOutput(output)
            || independent_fg_startup_engine.load(std::memory_order_acquire) != kDlssMfgEngine
            || fg::input::route.FactorySource() != fg::input::Source::DLSS_G) return std::nullopt;
        uint32_t installed = 0;
        UINT size = sizeof(installed);
        if (SUCCEEDED(chain->GetPrivateData(kIndependentFrontendEngine, &size, &installed))) return std::nullopt;
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device)))
            || output.device != reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(device.Get()))) {
          return std::nullopt;
        }
        if (!IndependentFgEnabledForEngine(kDlssMfgEngine)) {
          return phase == fg::native_options::GameMfgPresentPhase::PREPARE ? std::optional(0u) : std::nullopt;
        }
        if (phase == fg::native_options::GameMfgPresentPhase::ACCEPTED
            && !temporal_dxgi::RecordUnwrappedStartup(chain, {.outcome = Startup::GAME_DLSS_MFG, .engine = kDlssMfgEngine})) {
          return std::nullopt;
        }
        const auto model = dlss_mfg_startup.load(std::memory_order_acquire);
        return (model.model == 0 || model.model == ui::independent_fg_panel::kDlssMfgFrayxelModel
                    || native_game_xefg::capacity.load(std::memory_order_acquire) == native_game_xefg::kLiveCapacity)
            ? dlss_mfg_multiplier.load(std::memory_order_relaxed) : model.multiplier;
      }, &ReadDlssMfgDynamic, &ReadStreamlineReflexLimit,
          sync.status == 0 && sync.value == driver_game_settings::kVsyncApp, &ImplicitMfgRate, &ImplicitDynamicMfgRate);
    }
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    const bool dx12 = SUCCEEDED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&queue)));
    // An upstream FG provider can reach the native factory through ReShade's
    // trampoline. Its own creation must not acquire a second presenting owner.
    // A provider DLL merely loaded in the process does not claim this call.
    const auto creation_provider = [](const void* address) -> std::filesystem::path {
      HMODULE caller = nullptr;
      if (address == nullptr
          || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 static_cast<LPCWSTR>(address), &caller)) return {};
      std::array<wchar_t, MAX_PATH> file{};
      const auto length = GetModuleFileNameW(caller, file.data(), static_cast<DWORD>(file.size()));
      if (length == 0 || length == file.size()) return {};
      auto name = std::filesystem::path(file.data()).filename();
      if (fg::input::route.FactorySource() == fg::input::Source::DLSS_G
          && (_wcsicmp(name.c_str(), L"sl.dlss_g.dll") == 0 || _wcsicmp(name.c_str(), L"nvngx_dlssg.dll") == 0)) {
        if (const auto sl2 = GetModuleHandleW(L"sl.interposer.dll");
            sl2 && GetProcAddress(sl2, "slGetNewFrameToken")) return {};
      }
      if (fg::input::route.FactorySource() == fg::input::Source::FSR_FG
          && native_fg_input::ffx::configuration.Find(caller).module) return {};
      if (fg::input::route.FactorySource() == fg::input::Source::XESS_FG && fg::xefg::HasGameHooks(caller)) return {};
      if (_wcsicmp(name.c_str(), L"libxess_fg.dll") == 0
          || _wcsicmp(name.c_str(), L"libxess_fg_dx12.dll") == 0
          || _wcsicmp(name.c_str(), L"nvngx_dlssg.dll") == 0
          || _wcsicmp(name.c_str(), L"sl.dlss_g.dll") == 0
          || _wcsicmp(name.c_str(), L"amd_fidelityfx_dx12.dll") == 0
          || _wcsicmp(name.c_str(), INDEPENDENT_FFX_DX12_DLL) == 0) return name;
      return {};
    };
    const bool fsr30_input = window_mfg && fg::input::route.FactorySource() == fg::input::Source::FSR_30_FG;
    std::array<void*, 24> stack{};
    const auto depth = CaptureStackBackTrace(1, fsr30_input ? static_cast<DWORD>(stack.size()) : 12, stack.data(), nullptr);
    const auto from_streamline = [game_sl](const void* address) {
      MEMORY_BASIC_INFORMATION mapping{};
      return game_sl && address && VirtualQuery(address, &mapping, sizeof(mapping)) != 0 && mapping.AllocationBase == game_sl;
    };
    const bool game_sl_v2 = game_sl && GetProcAddress(game_sl, "slGetNewFrameToken")
        && GetProcAddress(game_sl, "slGetFeatureFunction");
    const bool game_sl_factory = game_sl_v2
        && (from_streamline(request->call_origin) || std::any_of(stack.begin(), stack.begin() + depth, from_streamline));
    // Native SL ownership exists independently of Nexus' FG switch. For an
    // HDR-only request require the actual provider in this creation stack,
    // not a loaded DLL or the user's selected Nexus input.
    const bool native_hdr_owner = dx12 && use_hdr && !game_mfg_route && game_sl_factory
        && fg::native_options::GameHasMfgProvider(request->call_origin, {stack.data(), depth}, true);
    if (!native_hdr_owner) {
      if (const auto provider = creation_provider(request->call_origin); !provider.empty()) {
        return decline(Startup::EXTERNAL_PENDING, provider, "direct_call_origin");
      }
      for (auto position = stack.begin(); position != stack.begin() + depth; ++position) {
        if (const auto provider = creation_provider(*position); !provider.empty()) {
          return decline(Startup::EXTERNAL_PENDING, provider, "nested_factory_stack");
        }
      }
    }
    // FSR 3.0 replaces the application's ordinary chain with a backend-owned
    // chain. Opening and retiring Streamline on the former can leave stale
    // plugin callbacks when the actual interpolation chain initializes it.
    if (fsr30_input && !native_hdr_owner) {
      const auto from_backend = [](const void* address) {
        return native_fg_input::fsr30::IsDx12Backend(reinterpret_cast<uintptr_t>(address));
      };
      if (!from_backend(request->call_origin) && std::none_of(stack.begin(), stack.begin() + depth, from_backend)) {
        return decline(Startup::EXTERNAL_PENDING, L"FSR 3.0", "await_interpolation_swapchain");
      }
    }
    std::shared_ptr<client::Module> module;
    {
      std::shared_lock lock(client::modules.mutex);
      module = client::modules.current;
      if (module == nullptr) return decline(client::modules.status == client::CompanionStatus::MISSING_OR_INCOMPATIBLE
                                              ? Startup::MISSING_COMPONENTS : Startup::FAILED);
    }
    std::filesystem::path library;
    namespace panel = ui::independent_fg_panel;
    if (independent && !native_hdr_owner
        && !panel::SupportsInputRoute(fg::input::route.FactorySource(), dx12, static_cast<panel::Engine>(engine), dlss_model)) {
      return decline(Startup::UNSUPPORTED);
    }
    if (dx12 && game_sl_v2 && (game_mfg_route || native_hdr_owner)) {
      if (native_hdr_owner || (game_sl_factory
          && fg::native_options::GameHasMfgProvider(request->call_origin, {stack.data(), depth}))) {
#if defined(NR_NEXUS_DEV_CONTROL)
        if (use_hdr) GuardHook([&] {
          // The original factory stack is already captured for ownership. Record
          // basenames only, before returning the native provider's creation call.
          const auto module_name = [](const void* address) -> std::string {
            HMODULE image = nullptr;
            if (!address || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                    | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    static_cast<LPCWSTR>(address), &image)) return "unknown";
            std::array<wchar_t, MAX_PATH> path{};
            const auto size = GetModuleFileNameW(image, path.data(), static_cast<DWORD>(path.size()));
            if (!size || size == path.size()) return "unknown";
            return std::filesystem::path(path.data()).filename().string();
          };
          const auto& desc = *request->description;
          std::ostringstream evidence;
          evidence << "native SL HDR factory: owner=game_streamline factory=" << request->factory
                   << " queue=" << queue.Get() << " window=" << request->window
                   << " format=" << desc.Format << " extent=" << desc.Width << 'x' << desc.Height
                   << " buffers=" << desc.BufferCount << " usage=" << desc.BufferUsage
                   << " flags=" << desc.Flags << " call_origin=" << module_name(request->call_origin)
                   << " stack=";
          for (auto position = stack.begin(); position != stack.begin() + depth; ++position) {
            evidence << module_name(*position) << ';';
          }
          Log(reshade::log::level::info, evidence.str());
        });
#endif
        // Frayxel uses the game's existing NGX evaluation queue and an
        // independently observed post-submit fence, never another writer.
        if (game_mfg_route && !native_dlss && !frayxel) {
          const auto request = dlss_mfg_startup.load(std::memory_order_acquire).multiplier;
          RuntimeLock runtime_lock(runtime_mutex);
          const auto tensor_asset = (standalone_xefg_tensor_core.load(std::memory_order_relaxed)
              ? module->assets / L"xefg_cuda_layers.fatbin" : std::filesystem::path{});
          if (!fg::PinRuntimeCallback() || !native_game_xefg::Prepare(
                  module->assets / INDEPENDENT_XEFG_DX12_DLL, module->assets / INDEPENDENT_XELL_DX12_DLL,
                  tensor_asset, request - 1)) {
            return decline(Startup::MISSING_COMPONENTS);
          }
        }
        // Keep original game Streamline in charge of generation, Reflex and
        // pacing. HDR is a transport after its SDR output, not a new FG owner.
        Microsoft::WRL::ComPtr<ID3D12Device> native_device;
        const bool native_queue = use_hdr && (!independent || game_mfg_route) && queue && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT
            && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&native_device))) && native_device->GetNodeCount() == 1;
        const bool transport_supported = module->create_frontend12
            && GetProcAddress(module->image, temporal_dxgi::SUPPORTS_NATIVE_SL_HDR_TRANSPORT);
        if (temporal_dxgi::native_sl_hdr::Eligible(use_hdr, true, independent, game_mfg_route,
            request->hwnd_factory, request->description->Format, request->description->SampleDesc.Count,
            native_queue, transport_supported)) {
          auto enhancement = hdr_output::MakeOutput(queue.Get(), sr::Api::DX12, request->window,
              request->description->Format, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
              hdr::OutputPolicy::PQ_REQUIRED, request->restrict_output, true);
          if (enhancement) {
            auto native_functions = video::kDirectWindowFunctions;
            native_functions.create = +[](const CreateWindowDx12* info, void** configured, IDXGISwapChain4** chain) noexcept {
              if (!info || info->observer_context || !configured || !chain) return WindowResult::INVALID_INPUT;
              // Preserve the normal real format-rejection path, but never
              // install a DirectWindow pacing hint for the original game owner.
              video::DirectSubmission creation;
              creation.hdr_upgrade = true;
              auto request = *info;
              request.observer_context = &creation;
              const auto result = video::kDirectWindowFunctions.create(&request, configured, chain);
              if (result != WindowResult::READY) return result;
              static_cast<video::DirectWindow*>(*configured)->output = nullptr;
              const auto version = temporal_dxgi::NATIVE_SL_HDR_TRANSPORT_VERSION;
              if (!*chain || FAILED((*chain)->SetPrivateData(temporal_dxgi::NATIVE_SL_HDR_TRANSPORT, sizeof(version), &version))) {
                if (*chain) std::exchange(*chain, nullptr)->Release();
                video::kDirectWindowFunctions.destroy(std::exchange(*configured, nullptr));
                return WindowResult::FAILED;
              }
              return result;
            };
            temporal_dxgi::CreateFrontendDx12 create{
                .abi_version = HDR_FRONTEND_ABI_VERSION,
                .window = {.queue = queue.Get(), .factory = request->factory, .window = request->window,
                    .description = request->description, .fullscreen = request->fullscreen},
                .functions = native_functions, .callbacks = {}, .hdr = enhancement.Get()};
            void* configured = nullptr;
            const auto result = module->create_frontend12(&create, &configured, output);
            if (result == WindowResult::READY && *output) {
              if (!temporal_dxgi::RecordUnwrappedStartup(*output, {.outcome = Startup::GAME_DLSS_MFG, .engine = engine})) {
                std::exchange(*output, nullptr)->Release();
                return E_FAIL;
              }
              if (module->retain_frontend_module) module->retain_frontend_module();
              report("native_sl_hdr_transport_attached");
              return S_OK;
            }
            // A real format exclusion leaves the original game owner untouched.
            // Other creation/device failures must not masquerade as a success.
            if (!HdrCreationRefused(result) || configured || *output) {
              if (*output) std::exchange(*output, nullptr)->Release();
              report("native_sl_hdr_transport_failed");
              return E_FAIL;
            }
          }
        }
        return decline(Startup::GAME_DLSS_MFG);
      }
      // DLSS-G input and generation share the game's Streamline session.
      // A late provider can still be confirmed by its first accepted Present.
      if (game_mfg_route && (native_dlss || frayxel)) return decline(Startup::EXTERNAL_PENDING, L"sl.interposer.dll", "await_game_dlssg");
    }
    auto create_frontend12 = module->create_frontend12;
    CreateConfiguredFrontendWithReceiptDx11Fn create_vfg_frontend11 = nullptr;
    VfgStreamlineCreate streamline;
    if (dlss_mfg) {
      streamline.directory = module->assets / L"streamline";
      streamline.initial = initial;
      if (!std::filesystem::exists(streamline.directory / L"sl.interposer.dll")) return decline(Startup::MISSING_COMPONENTS);
    }
    if (direct_output) {
      if (fg::xefg::HasExternalReceiver(request->window)) return decline(Startup::EXTERNAL_PENDING);
      library = module->assets;
    } else if (use_vfg) {
      if (dx12) {
        create_frontend12 = reinterpret_cast<temporal_dxgi::CreateFrontendDx12Fn>(
            GetProcAddress(module->image, temporal_dxgi::CREATE_NVIDIA_VFG_FRONTEND_DX12));
        if (create_frontend12 == nullptr) return decline(Startup::MISSING_COMPONENTS);
      } else {
        create_vfg_frontend11 = reinterpret_cast<CreateConfiguredFrontendWithReceiptDx11Fn>(
            GetProcAddress(module->image, "NexusTemporalCreateNvidiaVfgMetadataFrontendDx11"));
        if (create_vfg_frontend11 == nullptr) {
          create_vfg_frontend11 = reinterpret_cast<CreateConfiguredFrontendWithReceiptDx11Fn>(
              GetProcAddress(module->image, "NexusTemporalCreateNvidiaVfgFrontendDx11"));
        }
        if (create_vfg_frontend11 == nullptr) return decline(Startup::MISSING_COMPONENTS);
      }
      if (fg::xefg::HasExternalReceiver(request->window)) return decline(Startup::EXTERNAL_PENDING);
      library = VfgSdkDirectory(module->assets);
    } else if (window_mfg) {
      if (!native_dlss && !frayxel && (!std::filesystem::exists(module->assets / INDEPENDENT_XEFG_DX12_DLL)
          || !std::filesystem::exists(module->assets / INDEPENDENT_XELL_DX12_DLL))) return decline(Startup::MISSING_COMPONENTS);
      library = std::move(streamline.directory);
    } else {
      // The Opti input uses its canonical basename; this owner uses the pinned signed image.
      library = module->assets / (use_xefg ? INDEPENDENT_XEFG_DX12_DLL : INDEPENDENT_FFX_DX12_DLL);
      if (!std::filesystem::exists(library)
          || (use_xefg && !std::filesystem::exists(module->assets / INDEPENDENT_XELL_DX12_DLL))) {
        return decline(Startup::MISSING_COMPONENTS);
      }
    }
    const auto& functions = (direct_output ? video::kDirectWindowFunctions
        : window_mfg ? kDlssMfgFunctions : use_xefg ? kStandaloneXeFGWindowFunctions
        : use_vfg ? kStandaloneVfgWindowFunctions : module->window);
    if (functions.create == nullptr || functions.prepare == nullptr || functions.present == nullptr) {
      return decline(Startup::MISSING_COMPONENTS);
    }
    // The VFG SDK can live outside the package. Pass the package SL directory
    // separately to the synchronous factory without extending the companion ABI.
    if (legacy && !legacy->Current()) return decline(Startup::NOT_REQUESTED);
    DxgiMfgCreation mfg_creation{.legacy = legacy, .initial = initial, .rebind = rebind};
    CreateWindowDx12 window{.factory = request->factory, .window = request->window, .description = request->description,
                            .fullscreen = request->fullscreen, .library_path = library.c_str(),
                            .observer_context = (dlss_mfg && use_vfg ? static_cast<void*>(&streamline)
                                : window_mfg && (legacy || initial || rebind) ? static_cast<void*>(&mfg_creation) : nullptr)};
    const auto xe_create = [&]<StandaloneXeFGHandoff Path>() {
      return (initial ? &CreateStandaloneXeFGForOutput<Path, true> : &CreateStandaloneXeFGForOutput<Path>);
    };
    void* owner = nullptr;
    WindowResult result = WindowResult::INVALID_INPUT;
    const auto hdr_policy = use_xefg || dlss_mfg ? hdr::OutputPolicy::PQ_REQUIRED : hdr::OutputPolicy::EITHER;
    const bool fsr_hudless = module->hdr_transport_frontend && &functions == &module->window;
    const bool can_transport = hdr_policy == hdr::OutputPolicy::PQ_REQUIRED
        && hdr_output::AllowsFgTransport(*request->description) && (!dx12 || request->description->SampleDesc.Count == 1);
    const bool needs_transport = can_transport && NeedsHdrTransport(request->description->Format);
    bool transport_only = false;
    const auto make_output = [&](ID3D12CommandQueue* output_queue, sr::Api api) {
      if (use_hdr && !needs_transport && (!dx12 || request->description->SampleDesc.Count == 1)) {
        if (auto enhancement = hdr_output::MakeOutput(output_queue, api, request->window, request->description->Format,
                                                       window.color_space, hdr_policy, request->restrict_output)) return enhancement;
      }
      if (!can_transport || (!needs_transport && !module->hdr_transport_frontend)) {
        return Microsoft::WRL::ComPtr<hdr_output::Output>{};
      }
      // The DXGI default for an FP16 application swapchain is linear BT.709.
      // Keep the game description intact; only the private writer requires PQ.
      auto transport = hdr_output::MakeOutput(output_queue, api, request->window, request->description->Format,
          FrontendColorSpace(request->description->Format, window.color_space), hdr_policy,
          request->restrict_output, false, !needs_transport);
      transport_only = transport != nullptr;
      return transport;
    };
    const auto frontend_abi = [&](bool hdr, bool video) {
      if (fsr_hudless || (transport_only && module->hdr_transport_frontend)) return HDR_TRANSPORT_FRONTEND_ABI_VERSION;
      if (hdr) return GetProcAddress(module->image, SUPPORTS_HDR_HOST_GUI_FRONTEND)
          ? HDR_HOST_GUI_FRONTEND_ABI_VERSION : HDR_FRONTEND_ABI_VERSION;
      return video ? VIDEO_FRONTEND_ABI_VERSION : WINDOW_ABI_VERSION;
    };
    if (dx12) {
      if (create_frontend12 == nullptr) return decline(Startup::MISSING_COMPONENTS);
      window.queue = queue.Get();
      auto frontend_functions = functions;
      if (use_vfg) {
        frontend_functions.create = +[](const CreateWindowDx12* info, void** configured, IDXGISwapChain4** chain) noexcept {
          return CreateStandaloneVfg(info, configured, chain, true);
        };
      } else if (use_xefg) {
        if (GetProcAddress(module->image, temporal_dxgi::SUPPORTS_XEFG_HANDOFF) != nullptr) {
          frontend_functions.create = xe_create.operator()<StandaloneXeFGHandoff::DX12>();
        } else {
          frontend_functions.create = xe_create.operator()<StandaloneXeFGHandoff::NONE>();
        }
      }
      auto filter = use_video ? video::MakeOutput(queue.Get(), sr::Api::DX12) : nullptr;
      auto enhancement = make_output(queue.Get(), sr::Api::DX12);
      if (needs_transport && !enhancement) return decline(Startup::UNSUPPORTED);
      if (direct_output && !filter && !enhancement) return decline(Startup::UNSUPPORTED);
      temporal_dxgi::CreateFrontendDx12 create{
          .abi_version = frontend_abi(enhancement != nullptr, filter != nullptr),
          .window = window, .functions = frontend_functions,
          .callbacks = {.prepare = +[](const temporal_dxgi::Dx12SourceFrame* source, WindowFrameDx12* frame, void*) noexcept {
            try {
              UpdateDxgiFfxPacing(source->application, source->buffer_generation);
              return PrepareIndependentWindow(source->application, nullptr, frame, source);
            } catch (...) {
              return false;
            }
          }, .submitted = AfterIndependentWindowFrame<temporal_dxgi::Dx12SourceFrame>, .context = &temporal_callbacks_active},
          .video = filter.Get(), .hdr = enhancement.Get(), .record_hdr_host_gui = &hdr_output::RecordHostGui,
          .resolve_fsr_hudless = (fsr_hudless ? &ResolveStandaloneFsrHudless : nullptr),
          .transport_only = transport_only && module->hdr_transport_frontend};
      if (direct_output) {
        create.callbacks = {};
        create.window.observer_context = enhancement ? enhancement->Direct() : filter->Direct();
      }
      const auto open = [&] {
        if (!direct_output || !bridge::IsCarrierProcess()) return create_frontend12(&create, &owner, output);
        return video::OpenCarrierDirect(create, create_frontend12, &owner, output,
            +[](void* window_owner, UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
              return static_cast<video::DirectWindow*>(window_owner)->PresentCarrier(sync, flags, receipt,
                                                                                   kIndependentFrontendEngine);
            });
      };
      result = open();
      if (!owner && !*output && hdr_output::MayRetryLinear(hdr_policy, enhancement.Get(), result)) {
        auto linear = hdr_output::MakeOutput(queue.Get(), sr::Api::DX12, request->window,
            request->description->Format, window.color_space, hdr::OutputPolicy::SCRGB_REQUIRED, request->restrict_output);
        if (linear) {
          enhancement = std::move(linear);
          create.hdr = enhancement.Get();
          if (direct_output) create.window.observer_context = enhancement->Direct();
          result = open();
        }
      }
      if (enhancement && !transport_only && HdrCreationRefused(result) && !owner && !*output && (independent || filter)) {
        hdr_output::Declined(hdr::State::FAILED, "hdr_frontend_unsupported");
        create.abi_version = frontend_abi(false, filter != nullptr);
        create.hdr = nullptr;
        if (direct_output) create.window.observer_context = filter->Direct();
        result = open();
      }
    } else {
      if (!use_vfg && ((guided || frayxel || direct_output) ? module->create_configured_frontend11 == nullptr
                                                : module->create_frontend11 == nullptr)) {
        return decline(Startup::MISSING_COMPONENTS);
      }
      if ((guided || frayxel) && fg::xefg::HasExternalReceiver(request->window)) {
        return decline(Startup::EXTERNAL_PENDING, L"libxess_fg.dll", "registered_external_xefg_hwnd");
      }
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
      if (FAILED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&device)))) return decline(Startup::UNSUPPORTED);
      device->GetImmediateContext(context.GetAddressOf());
      if (context == nullptr || EnsureBridgeUp(context.Get(), false) != kBridgeReady
          || !renodx::utils::directx::SameNativeObject(bridge.device11_base, device.Get())) return decline(Startup::FAILED);
      window.queue = bridge.queue;
      auto filter = use_video ? video::MakeOutput(bridge.queue, sr::Api::DX11, scene_sr) : nullptr;
      auto enhancement = make_output(bridge.queue, sr::Api::DX11);
      if (needs_transport && !enhancement) return decline(Startup::UNSUPPORTED);
      if (direct_output && !filter && !enhancement) return decline(Startup::UNSUPPORTED);
      CreateFrontendDx11 create{.abi_version = frontend_abi(enhancement != nullptr, filter != nullptr),
                                      .application_device = bridge.device11_base,
                                      .application_context = bridge.context_native,
                                      .bridge_device = bridge.device12,
                                      .window = window,
                                      .callbacks = {.prepare = +[](const Dx11SourceFrame* source, WindowFrameDx12* frame,
                                                                  void* context) noexcept {
                                                      return PrepareIndependentDx11Frame(source, frame, nullptr, context);
                                                    },
                                                    .submitted = AfterIndependentWindowFrame<Dx11SourceFrame>,
                                                    .context = &temporal_callbacks_active},
                                      .video = filter.Get(), .hdr = enhancement.Get(), .record_hdr_host_gui = &hdr_output::RecordHostGui,
                                      .resolve_fsr_hudless = (fsr_hudless ? &ResolveStandaloneFsrHudless : nullptr),
                                      .transport_only = transport_only && module->hdr_transport_frontend};
      if (direct_output) {
        create.callbacks = {};
        create.window.observer_context = enhancement ? enhancement->Direct() : filter->Direct();
      }
      auto dx11_functions = functions;
      if (window_mfg) dx11_functions.create = &CreateStandaloneDlssMfg<false>;
      if (use_xefg && GetProcAddress(module->image, SUPPORTS_XEFG_HANDOFF_DX11) != nullptr) {
        dx11_functions.create = xe_create.operator()<StandaloneXeFGHandoff::DX11>();
      } else if (use_xefg) {
        dx11_functions.create = xe_create.operator()<StandaloneXeFGHandoff::DX11_LEGACY>();
      }
      const auto open = [&] {
        if (use_vfg) {
          const auto prepare_metadata = +[](const Dx11SourceFrame* source, WindowFrameDx12* frame,
                                            Dx11PrepareReceipt* receipt, void*) noexcept {
            try {
              return PrepareIndependentWindow(source->application, source, frame, nullptr, receipt);
            } catch (...) {
              return false;
            }
          };
          return create_vfg_frontend11(&create, &dx11_functions, prepare_metadata, &owner, output);
        }
        if ((guided || frayxel) && module->create_configured_frontend_with_receipt11 != nullptr) {
          return module->create_configured_frontend_with_receipt11(&create, &dx11_functions, &PrepareIndependentDx11Frame,
                                                                     &owner, output);
        }
        if (guided || frayxel || direct_output) {
          return module->create_configured_frontend11(&create, &dx11_functions, &owner, output);
        }
        return module->create_frontend11(&create, &owner, output);
      };
      result = open();
      if (!owner && !*output && hdr_output::MayRetryLinear(hdr_policy, enhancement.Get(), result)) {
        auto linear = hdr_output::MakeOutput(bridge.queue, sr::Api::DX11, request->window,
            request->description->Format, window.color_space, hdr::OutputPolicy::SCRGB_REQUIRED, request->restrict_output);
        if (linear) {
          enhancement = std::move(linear);
          create.hdr = enhancement.Get();
          if (direct_output) create.window.observer_context = enhancement->Direct();
          result = open();
        }
      }
      if (enhancement && !transport_only && HdrCreationRefused(result) && !owner && !*output && (independent || filter)) {
        hdr_output::Declined(hdr::State::FAILED, "hdr_frontend_unsupported");
        create.abi_version = frontend_abi(false, filter != nullptr);
        create.hdr = nullptr;
        if (direct_output) create.window.observer_context = filter->Direct();
        result = open();
      }
    }
    if (result != WindowResult::READY || *output == nullptr) {
      if (const auto route = route_retirement(PendingStandaloneXeFGWindowRetirement(request->window), result);
          route != S_OK) return route;
      const bool excluded = dlss_mfg && initial && initial->excluded != InitialXeSSAdmission::Reason::NONE;
      return decline(excluded || HdrCreationRefused(result) ? Startup::UNSUPPORTED : Startup::FAILED);
    }
    if (legacy && (!legacy->Current() || !*output)) {
      if (*output) std::exchange(*output, nullptr)->Release();
      return decline(Startup::NOT_REQUESTED);
    }
    const ui::independent_fg_panel::DlssMfgChoice installed_choice{dlss_model, legacy ? legacy->values.multiplier
        : rebind ? rebind->choice.multiplier : dlss_mfg_startup.load(std::memory_order_acquire).multiplier};
    if (dlss_mfg && FAILED((*output)->SetPrivateData(kIndependentFrontendMfgChoice, sizeof(installed_choice), &installed_choice))) {
      std::exchange(*output, nullptr)->Release();
      return decline(Startup::FAILED);
    }
    if (scene_sr) {
      const uint32_t marker = 1;
      if (FAILED((*output)->SetPrivateData(SCENE_SR_FRONTEND_DXGI, sizeof(marker), &marker))) {
        std::exchange(*output, nullptr)->Release();
        return decline(Startup::FAILED);
      }
      // Preserve the actual fullscreen output chosen before independent
      // source scaling. Ordinary windows must not become fullscreen.
      RECT client{};
      MONITORINFO monitor{.cbSize = sizeof(monitor)};
      uint32_t fullscreen = (request->fullscreen && !request->fullscreen->Windowed);
      if (!fullscreen && GetClientRect(request->window, &client)
          && GetMonitorInfoW(MonitorFromWindow(request->window, MONITOR_DEFAULTTONEAREST), &monitor)) {
        MapWindowPoints(request->window, nullptr, reinterpret_cast<POINT*>(&client), 2);
        fullscreen = EqualRect(&client, &monitor.rcMonitor);
      }
      (*output)->SetPrivateData(SCENE_SR_OUTPUT_FULLSCREEN_DXGI, sizeof(fullscreen), &fullscreen);
    }
    const HRESULT registered = independent ? (*output)->SetPrivateData(kIndependentFrontendEngine, sizeof(engine), &engine)
                                           : S_FALSE;
    if (FAILED(registered) && dlss_mfg) {
      std::exchange(*output, nullptr)->Release();
      return decline(Startup::FAILED);
    }
    if (legacy && !fallback && registered == S_OK) legacy->attached.store(true, std::memory_order_release);
    if (SUCCEEDED(registered) && dx12 && (guided || frayxel)) {
      fg::input::route.Attach(reinterpret_cast<uintptr_t>(*output), reinterpret_cast<uintptr_t>(request->window));
    }
    if (guided || (frayxel && fg::input::route.FactorySource() != fg::input::Source::NEXUS)) {
      if (queue != nullptr) {
        auto* native = queue.Get();
        renodx::utils::directx::NativeFromReShadeProxy(&native);
        GuardHook([&] { InstallQueueCompletionHooks(native); });
      }
      if (guided) {
        standalone_xefg_frontend.store(reinterpret_cast<uintptr_t>(*output), std::memory_order_release);
      }
    }
    report(queue != nullptr ? "attached_dx12" : "attached_dx11");
    // A host may unregister the add-on while an application still owns the
    // frontend. The companion supplies a process-local lease for that vtable,
    // independent of the add-on's replaceable callback registration.
    if (module->retain_frontend_module != nullptr) module->retain_frontend_module();
    return S_OK;
  } catch (...) {
    if (const auto route = route_retirement(PendingStandaloneXeFGWindowRetirement(request->window));
        route != S_OK) return route;
    return decline(Startup::FAILED);
  }
}

inline HRESULT CreateIndependentDxgi(
    const temporal_dxgi::FactoryRequest* request, IDXGISwapChain4** output, void*) noexcept {
  using namespace temporal_backend;
  using Status = temporal_dxgi::StartupOutcome;
  if (!request || !output || !request->description || !request->window || !request->device_or_queue) return S_FALSE;
  // The native backbuffer storage can be recreated after the startup
  // factory scope ended. It is an owned internal allocation, not a new game.
  if (GetPropW(request->window, HIDDEN_DX11_STORAGE_WINDOW)) return S_FALSE;
  try {
    const auto intent = ReadFgRouteIntent();
    auto& transfer = carrier_output_rebind;
    if (transfer.window && request->window == transfer.window && !transfer.attempted && request->hwnd_factory
        && transfer.queue == renodx::utils::directx::NativeIdentity(request->device_or_queue) && transfer.Current()) {
      transfer.attempted = true;
      // The active user request may have changed while the old provider
      // drained. Do not attach a superseded model or claim the fallback.
      if (intent.revision != transfer.revision || intent.pending_algorithm || intent.legacy_xefg_streamline
          || RequestedIndependentFgEnabled() != (transfer.fg != 0)
          || (transfer.fg && transfer.fg != independent_dxgi_backend.load(std::memory_order_acquire) + 1)
          || (transfer.fg == kDlssMfgEngine + 1 && transfer.choice.model != dlss_mfg_model.load(std::memory_order_acquire))) {
        return S_FALSE;
      }
      const auto result = CreateIndependentDxgiRoute(request, output, {}, false, {}, &transfer);
      if (result == S_OK && *output) transfer.installed = renodx::utils::directx::NativeIdentity(*output);
      return result;
    }
    const auto projected = pending_fg_startup_algorithm.load(std::memory_order_acquire);
    const bool pending = intent.pending_algorithm && *intent.pending_algorithm == projected;
    if (projected != UINT32_MAX && !pending && (intent.pending_algorithm
        || (intent.route.backend == kDlssMfgEngine && intent.route.model != dlss_mfg_startup.load(std::memory_order_acquire).model))) {
      return S_FALSE;  // The new selection requires another startup; never create the superseded trial model.
    }
    bool eligible = !intent.pending_algorithm && intent.legacy_xefg_streamline && intent.route.backend == 1 && EffectiveIndependentFgEnabled()
        && fg::input::route.FactorySource() != fg::input::Source::DLSS_G
        && hooks_enabled.load(std::memory_order_acquire) && temporal_callbacks_active.load(std::memory_order_acquire);
    if (eligible) {
      Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
      Microsoft::WRL::ComPtr<ID3D11Device> device11;
      const bool dx12 = SUCCEEDED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&queue)));
      const bool dx11 = !dx12 && SUCCEEDED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&device11)));
      std::shared_lock lock(client::modules.mutex);
      const auto& module = client::modules.current;
      eligible = module && (dx12 || dx11) && GetProcAddress(module->image, temporal_dxgi::BIND_XEFG_APPLICATION_LATENCY)
          && GetProcAddress(module->image, dx12 ? temporal_dxgi::SUPPORTS_XEFG_HANDOFF : SUPPORTS_XEFG_HANDOFF_DX11);
    }
    const auto input = fg::input::route.FactorySource();
    const bool implicit = pending || (!intent.pending_algorithm && intent.ImplicitXeSS()
        && independent_dxgi_backend.load(std::memory_order_relaxed) == kDlssMfgEngine && EffectiveIndependentFgEnabled()
        && input != fg::input::Source::DLSS_G);
    const auto current = (implicit ? std::make_shared<std::atomic_bool>(true) : nullptr);
    auto window = BeginLegacyMfgWindow(request->window, intent, eligible, current);
    if (!window) {
      if (!current) return CreateIndependentDxgiRoute(request, output);
      const auto initial = std::make_shared<InitialXeSSAdmission>();
      const auto dynamic = ReadDlssMfgDynamic();
      if (pending) {
        initial->algorithm = static_cast<fg_route_recommendation::Algorithm>(*intent.pending_algorithm);
        const auto raw = ReadFgRouteRaw();
        initial->demand = fg_route_demand::Read(raw, intent.route, initial->algorithm).demand;
        initial->streamline_matches = fg_route_demand::Matches(raw, intent.route, initial->algorithm, fg_route_recommendation::Method::STREAMLINE);
        initial->independent_matches = fg_route_demand::Matches(raw, intent.route, initial->algorithm, fg_route_recommendation::Method::NEXUS);
        initial->streamline_default = !raw.contains("NRDLSSMFGMultiplier") && !initial->demand.dynamic;
        if (!initial->demand.multiplier && !initial->demand.dynamic) {
          initial->demand = fg_route_demand::ForMethod(raw, initial->algorithm, fg_route_recommendation::Method::STREAMLINE);
        }
        if (!CurrentFgRouteRevision(intent.revision)) return S_FALSE;
      } else {
        initial->demand = {.multiplier = (dynamic.enabled ? dynamic.maximum : ImplicitMfgRate() ? 0u : dlss_mfg_multiplier.load()),
                           .dynamic = dynamic.enabled, .implicit_dynamic = ImplicitDynamicMfgRate()};
      }
      const auto hr = CreateIndependentDxgiRoute(request, output, {}, false, initial);
      // No physical swapchain was attempted when the current SDK issued this exclusion.
      // Ordinary creation failures, unknown capability, and previously delivering sessions have no such receipt.
      if (hr != S_FALSE || *output || input == fg::input::Source::DLSS_G || initial->excluded == InitialXeSSAdmission::Reason::NONE) return hr;
      const bool competing = fg::xefg::HasStandaloneReservation() || fg::xefg::OwnsStream()
          || fg::xefg::HasExternalReceiver(request->window)
          || PendingStandaloneXeFGWindowRetirement(request->window) != standalone_xefg_present::RetirementScope::NONE;
      if (!initial->CanSelectIndependent(current->load() && CurrentFgRouteRevision(intent.revision)
          && input == fg::input::route.FactorySource(), competing)) return hr;
      const auto fallback_hr = CreateIndependentDxgiRoute(request, output, {}, false, initial);
      if (pending && fallback_hr == S_OK && *output && CurrentFgRouteRevision(intent.revision)
          && input == fg::input::route.FactorySource()) {
        // The replacement frontend alone can attest to the retired trial. Do
        // not globalize this exclusion or persist it for future requests.
        const fg_route_recommendation::RetiredStreamlineTrial receipt{
            .revision = intent.revision, .algorithm = initial->algorithm, .reason = initial->excluded};
        (*output)->SetPrivateData(kRetiredStreamlineTrial, sizeof(receipt), &receipt);
      }
      return fallback_hr;
    }
    temporal_dxgi::StartupReceipt startup;
    auto local = *request;
    local.startup = &startup;
    const auto hr = CreateIndependentDxgiRoute(&local, output, window);
    if (request->startup) *request->startup = startup;
    if (hr != S_FALSE || *output || (startup.outcome != Status::FAILED && startup.outcome != Status::UNSUPPORTED
        && startup.outcome != Status::MISSING_COMPONENTS)) return hr;
    const bool competing = fg::xefg::OwnsStream() || fg::xefg::HasExternalReceiver(request->window)
        || PendingStandaloneXeFGWindowRetirement(request->window) != standalone_xefg_present::RetirementScope::NONE;
    if (!window->TakeFallback(competing)) return hr;
    return CreateIndependentDxgiRoute(request, output, window, true);
  } catch (...) {
    return S_FALSE;
  }
}

inline bool OnCreateTemporalDevice(reshade::api::device_api api, uint32_t&) {
  if (!hooks_enabled.load(std::memory_order_relaxed)) return false;
  if ((bridge::IsCarrierProcess() || independent_fg_enabled.load(std::memory_order_relaxed) != 0
       || video::OutputRequested() || hdr::Requested()
       || (api == reshade::api::device_api::d3d11 && video::SceneSrStartupRequested()))
      && (api == reshade::api::device_api::d3d12 || api == reshade::api::device_api::d3d11)
      && !bridge_creating_device) {
    GuardHook([] {
      temporal_backend::client::Load();
      std::shared_ptr<temporal_backend::client::Module> module;
      {
        std::shared_lock lock(temporal_backend::client::modules.mutex);
        module = temporal_backend::client::modules.current;
      }
      if (module != nullptr) {
        temporal_dxgi::InstallFactoryCallbacks({.create = CreateIndependentDxgi, .context = &temporal_callbacks_active});
      }
    });
  }
  return false;
}

inline void OnTemporalHostUnload() {
  temporal_backend::standalone_camera_source::Stop();
  standalone_camera_queue_order.store({}, std::memory_order_release);
  host_gui_dx12::UninstallPipelineCapture();
  {
    std::scoped_lock lock(present_fx::tail_registration_mutex);
    temporal_callbacks_active.store(false, std::memory_order_release);
    present_fx::tail_registered.store(false, std::memory_order_release);
  }
  temporal_backend::native_physical_diagnostic_draw.store(nullptr, std::memory_order_release);
  temporal_backend::native_physical_diagnostic_install.store(nullptr, std::memory_order_release);
  temporal_dxgi::UninstallFactoryCallbacks();
  fg::xefg::ConfigureSourceTemporalFeed(nullptr, nullptr);
  temporal_backend::opti_ffx::Stop();
  temporal_media::mf::Uninstall();
  RetryStandaloneXeFGRetirements();
  {
    RuntimeLock lock(runtime_mutex);
    native_game_xefg::Shutdown();
    native_game_frayxel::Shutdown();
  }
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::unique_lock lock(temporal_backend::client::modules.mutex);
    module = std::move(temporal_backend::client::modules.current);
  }
  if (module != nullptr) {
    if (module->clear_frontends11 != nullptr) module->clear_frontends11(&temporal_callbacks_active);
    if (module->clear_frontends12 != nullptr) module->clear_frontends12(&temporal_callbacks_active);
  }
  temporal_backend::client::GuideSubmission::CollectRetired();
  temporal_backend::StandaloneDepthDx11::PollRetired();
}
