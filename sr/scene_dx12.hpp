/*
 * Copyright (C) 2026
 * FSR2 handoff adapted from MFG Unlocker, live_d3d12.cpp (OnBuiltUpscaler)
 * Copyright (c) 2026 Michael Robles
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside dlss5::internal, after the shared SR dispatcher. Never
// rediscover the work performed inside a game SDK call or our own evaluation.
inline bool EmbeddedFsr2Requested(bool output_only) {
  if ((!output_only && !scene_feed::Enabled()) || !hooks_enabled.load(std::memory_order_acquire)
      || sr::ProviderCallScope::inside || sr::SourceScope::current || SuppressCommandStateObservation()
      || shutting_down.load(std::memory_order_acquire) || bridge::IsCarrierProcess()) return false;
  if (output_only) return PresentSrRequested();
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
      .depth_inverted = match.reversed.value_or(false), .dynamic_resolution = true,
      .reset = reset, .motion_view = match.motion.format, .output_view = match.output.format};

  const sr::provider_activity::OriginalCall12 call{
      provider, provider->latest.fetch_add(1, std::memory_order_acq_rel) + 1, OriginalGuidesRequested12()};
  // The game's accumulation is still its history. NGX writes to an isolated
  // result, so every non-success can run the original final dispatch once.
  bool replaced = false;
  if (frame.color.resource && frame.motion.resource && frame.depth.resource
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
