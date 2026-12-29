/*
 * Copyright (C) 2026
 * FSR2 handoff adapted from MFG Unlocker, live_d3d12.cpp (OnBuiltUpscaler)
 * Copyright (c) 2026 Michael Robles
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside dlss5::internal, after the shared SR dispatcher. Never
// rediscover the work performed inside a game SDK call or our own evaluation.
inline bool EmbeddedFsr2Requested() {
  if (!scene_feed::Enabled() || !hooks_enabled.load(std::memory_order_acquire)
      || sr::ProviderCallScope::inside || sr::SourceScope::current || SuppressCommandStateObservation()
      || shutting_down.load(std::memory_order_acquire) || bridge::IsCarrierProcess()) return false;
  return sr::enabled.load(std::memory_order_relaxed) || OriginalGuidesRequested12() != 0;
}

inline bool OnEmbeddedFsr2(reshade::api::command_list* commands, const scene_feed::fsr2_dx12::Match& match) {
  const auto owner = embedded_fsr2::Owner(commands->get_device());
  if (!owner) return false;
  const auto generation = scene_feed::Generation();
  uint64_t output_generation = 0, application_sequence = 0;
  if (!match.numbers.frame_index) {
    const auto native = reinterpret_cast<IUnknown*>(commands->get_device()->get_native());
    const auto id = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(native));
    const auto target = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(match.output.resource));
    std::optional<RuntimeLock> lock;
    if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
    const auto direct = output_framerate::FindPresentOwner(id, target);
    const auto route = direct ? output_framerate::ResolveRegisteredPresentOutput(direct) : output_framerate::OutputIdentity{};
    const auto [output, stream] = FindStandaloneGuideOwner(id, route, false);
    if (stream && stream->application_sequence) {
      output_generation = output.generation;
      application_sequence = stream->application_sequence;
    }
  }
  const auto now = SteadyNowNs();
  std::shared_ptr<sr::provider_activity::OriginalContext12> provider;
  bool reset = false, prior_replacement = false;
  float elapsed = 0.f;
  {
    std::unique_lock lock(owner->mutex);
    if (!owner->scene_provider) owner->scene_provider = sr::provider_activity::OriginalContext12::Create();
    provider = owner->scene_provider;
    if (!provider) return false;
    reset = owner->scene_history.Advance(generation, match.numbers, output_generation, application_sequence);
    prior_replacement = owner->scene_replaced;
    if (!reset && owner->scene_time_ns && now > owner->scene_time_ns) {
      elapsed = static_cast<float>(now - owner->scene_time_ns) / 1'000'000.f;
    }
    owner->scene_time_ns = now;
  }

  const auto& values = match.numbers;
  const auto image = [](const scene_feed::fsr2_dx12::Binding& view) {
    return sr::ResourceDx12{.resource = view.resource, .state = view.state};
  };
  // A provider lifetime is independent of the rotating set of output UAVs.
  // FSR stores a signed share of the rendered view; NGX takes render pixels.
  sr::FrameDx12 frame{
      .source = sr::Source::TEMPORAL, .context = reinterpret_cast<uintptr_t>(provider.get()),
      .command_list = reinterpret_cast<ID3D12GraphicsCommandList*>(commands->get_native()),
      .color = image(match.color), .motion = image(match.motion), .depth = image(match.depth),
      .output = image(match.output),
      .render_width = values.renderWidth, .render_height = values.renderHeight,
      .output_width = match.output.width, .output_height = match.output.height,
      .jitter_x = values.jitterX, .jitter_y = values.jitterY,
      .mv_scale_x = values.scaleX * static_cast<float>(values.renderWidth),
      .mv_scale_y = values.scaleY * static_cast<float>(values.renderHeight),
      .pre_exposure = values.pre_exposure, .frame_time_ms = elapsed,
      .hdr = match.color.format == DXGI_FORMAT_R16G16B16A16_FLOAT || match.color.format == DXGI_FORMAT_R11G11B10_FLOAT,
      .auto_exposure = true, .motion_jittered = values.jittered_motion,
      .depth_inverted = scene_depth::RawInverted(match.reversed), .dynamic_resolution = true,
      .reset = reset, .motion_view = match.motion.format, .output_view = match.output.format};

  const sr::provider_activity::OriginalCall12 call{
      provider, provider->latest.fetch_add(1, std::memory_order_acq_rel) + 1, OriginalGuidesRequested12()};
  // The game's accumulation is still its history. NGX writes to an isolated
  // result, so every non-success can run the original final dispatch once.
  bool replaced = false;
  if (!match.guides_only && frame.color.resource && frame.motion.resource && frame.depth.resource
      && UnifiedSrDx12Requested() && !PreferEstimatedMotion() && !match.output.simultaneous
      && match.output.state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && scene_feed::Enabled()) {
    frame.reset |= !prior_replacement;
    replaced = sr::DispatchDx12(frame) == sr::DispatchResult::SUCCESS;
    frame.reset = reset;
  }
  // No bookkeeping error after a commit may send the game down the other
  // branch. The caller's true output and input states are now restored.
  GuardHook([&] {
    {
      std::unique_lock lock(owner->mutex);
      owner->scene_replaced = replaced;
    }
    PublishProviderGuides12(frame, call, replaced);
    if (reset || replaced != prior_replacement) {
      std::ostringstream note;
      note << "Scene Feed DX12 embedded FSR2 layout=" << values.layout << " sequence=" << call.sequence
           << " render=" << frame.render_width << 'x' << frame.render_height
           << " output=" << frame.output_width << 'x' << frame.output_height
           << " jitter=" << values.jitterX << ',' << values.jitterY
           << " scale=" << frame.mv_scale_x << ',' << frame.mv_scale_y
           << " depth=" << (match.reversed ? (*match.reversed ? "reversed" : "normal") : "unknown")
           << " writer=" << (replaced ? "DLSS" : "game");
      Log(reshade::log::level::info, note.str());
    }
  });
  return replaced;
}

// MFG Unlocker live_d3d12.cpp TakePass / EventRefusal, adapted to the
// existing Nexus scratch-then-commit DLSS dispatcher and guide publisher.
inline bool OnSceneTaa12(reshade::api::command_list* commands, const scene_feed::taa_dx12::Offer& offer,
                         uint32_t groups_x, uint32_t groups_y, bool& original_recorded) {
  if (!scene_feed::Enabled() || offer.generation != scene_feed::Generation()) return false;
  const auto owner = embedded_fsr2::Owner(commands->get_device());
  if (!owner) return false;
  const auto now = SteadyNowNs();
  std::shared_ptr<sr::provider_activity::OriginalContext12> provider;
  bool delivered = false, reset = false;
  float elapsed = 0;
  {
    const std::lock_guard lock(owner->taa.mutex);
    auto& taa = owner->taa.Stream(offer.guides_only);
    if (!taa.provider) taa.provider = sr::provider_activity::OriginalContext12::Create();
    provider = taa.provider;
    if (!provider) return false;
    reset = offer.reset || taa.generation != offer.generation || taa.last_frame + 1 != offer.frame
        || taa.pipeline != offer.pipeline || taa.shape != offer.shape;
    delivered = !reset && taa.delivered + 1 == offer.frame;
    if (!reset && now > taa.last_ns) elapsed = static_cast<float>(now - taa.last_ns) / 1'000'000.f;
    taa.generation = offer.generation;
    taa.last_frame = offer.frame;
    taa.pipeline = offer.pipeline;
    taa.shape = offer.shape;
    taa.last_ns = now;
  }
  const sr::provider_activity::OriginalCall12 call{
      provider, provider->latest.fetch_add(1, std::memory_order_acq_rel) + 1, OriginalGuidesRequested12()};
  const auto context = reinterpret_cast<uintptr_t>(provider.get());
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(commands->get_native());
  const auto& region = offer.region;
  const auto image = [&](const scene_feed::fsr2_dx12::Binding& view) {
    return sr::ResourceDx12{view.resource, view.state, region.x, region.y};
  };
  sr::FrameDx12 frame{
      .source = sr::Source::TEMPORAL, .context = context, .command_list = list,
      .color = image(offer.color), .depth = image(offer.depth),
      .output = {offer.output.resource, offer.output.state},
      .render_width = region.width, .render_height = region.height,
      .output_width = offer.output.width, .output_height = offer.output.height,
      .jitter_x = offer.jitter_x, .jitter_y = offer.jitter_y,
      .mv_scale_x = static_cast<float>(region.width), .mv_scale_y = static_cast<float>(region.height),
      .frame_time_ms = elapsed,
      .hdr = offer.color.format == DXGI_FORMAT_R16G16B16A16_FLOAT || offer.color.format == DXGI_FORMAT_R11G11B10_FLOAT,
      .auto_exposure = true, .depth_inverted = scene_depth::RawInverted(offer.reversed), .dynamic_resolution = true,
      .reset = reset, .motion_view = DXGI_FORMAT_R16G16_FLOAT, .output_view = offer.output.format, .scene_taa = true};

  const bool sr_requested = UnifiedSrDx12Requested() && !PreferEstimatedMotion() && offer.replaceable;
  std::optional<::scene_feed::live_policy::JitterOffset> prediction;
  const auto contains = [&](const auto& view) {
    return uint64_t{region.x} + region.width <= view.width && uint64_t{region.y} + region.height <= view.height;
  };
  if ((call.configuration || sr_requested) && offer.motion.resource && offer.color.state != UINT_MAX && offer.motion.state != UINT_MAX
      && offer.color.resource != offer.motion.resource && contains(offer.color) && contains(offer.motion)) {
    GuardHook([&] {
      // Bind only the decoder's normalized current-to-previous UVs. Depth
      // stays available during learning or when a reading loses agreement.
      auto& registry = sr::internal::registry;
      std::shared_ptr<sr::internal::TaaMotion12> motion;
      {
        std::unique_lock lock(registry.mutex);
        if (!registry.devices) registry.devices = new sr::internal::DevicesDx12;
        auto& pools = registry.devices->taa_motion;
        for (auto& pool : pools) {
          if (pool->retired || pool->context != context) continue;
          if (pool->generation != offer.generation || pool->width != offer.color.width || pool->height != offer.color.height) {
            pool->retired = true;
            continue;
          }
          motion = pool;
          break;
        }
        if (!motion) {
          motion = std::make_shared<sr::internal::TaaMotion12>();
          motion->context = context;
          motion->generation = offer.generation;
          motion->width = offer.color.width;
          motion->height = offer.color.height;
          pools.push_back(motion);
        }
      }
      frame.motion.resource = motion->Decode(list, offer, sr_requested && !offer.phase ? &prediction : nullptr);
    });
  }

  bool replaced = false;
  if (prediction) {
    frame.jitter_x = prediction->x;
    frame.jitter_y = prediction->y;
  } else if (!offer.phase) {
    // A real zero phase is meaningful. PublishProviderGuides12 uses
    // finiteness to distinguish an unavailable measurement from zero.
    frame.jitter_x = frame.jitter_y = std::numeric_limits<float>::quiet_NaN();
  }
  if (sr_requested && (offer.phase || prediction) && frame.depth.resource && frame.motion.resource
      && offer.output.state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && scene_feed::Enabled()) {
    if (offer.auxiliary) {
      // The game's other UAVs, including its own history, must still be
      // produced exactly once. This is independent of our success receipt.
      const InjectedCommandScope inside;
      original_recorded = true;
      list->Dispatch(groups_x, groups_y, 1);
    }
    frame.reset |= !delivered;
    replaced = sr::DispatchDx12(frame) == sr::DispatchResult::SUCCESS;
    frame.reset = reset;
  }
  PublishProviderGuides12(frame, call, replaced);
  GuardHook([&] {
    if (!reset && replaced == delivered) return;
    std::ostringstream note;
    note << (offer.guides_only ? "Scene Feed DX12 guides sequence=" : "Scene Feed DX12 TAA sequence=") << call.sequence
         << " render=" << frame.render_width << 'x' << frame.render_height
         << " output=" << frame.output_width << 'x' << frame.output_height
         << " motion=" << (frame.motion.resource ? "decoded" : "learning")
         << " depth=" << (!frame.depth.resource ? "missing" : !offer.reversed ? "unknown"
                            : *offer.reversed ? "reversed" : "normal")
         << " phase=" << (offer.phase ? "measured" : prediction ? "periodic" : "waiting")
         << " jitter=" << frame.jitter_x << ',' << frame.jitter_y
         << " auxiliary=" << original_recorded << " writer=" << (replaced ? "DLSS" : "game");
    Log(reshade::log::level::info, note.str());
  });
  return replaced;
}
