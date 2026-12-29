/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

struct MonitorStreamlineGroup {
  uint32_t delivered = 0;
  bool dynamic = false;
  bool disabled = false;
  uint32_t submitted = 0;
  bool operator==(const MonitorStreamlineGroup&) const = default;

  static MonitorStreamlineGroup FromRate(const temporal_backend::dlss_mfg::LiveRateStatus& rate) noexcept {
    return {.delivered = rate.delivered, .dynamic = rate.dynamic.enabled || rate.driver_dynamic, .submitted = rate.submitted};
  }

  static std::optional<MonitorStreamlineGroup> FromIndependent(
      const ui::independent_fg_panel::Runtime& actual, bool disabled) noexcept {
    if (actual.owner != ui::independent_fg_panel::Owner::NEXUS_DLSS_MFG) return std::nullopt;
    auto group = FromRate(actual.dlss_rate.value_or(temporal_backend::dlss_mfg::LiveRateStatus{}));
    group.disabled = disabled;
    const bool submitted = actual.UsesVfgStreamline() ? actual.generated_submitted
        : actual.first_color_read_submitted && actual.generation_scheduled;
    if (!submitted && group.delivered > 1) group.delivered = 0;
    return group;
  }
};

// Composed after the configuration adapters. Only the selected GUI runtime
// owns this cache and ImGui geometry; other callbacks publish atomic intent.
struct MonitorSnapshot {
  NrVerdict verdict;
  ui::CardInputs inputs;
  ui::StatusCard card;
  ui::MonitorInputs monitor;
  ui::StatusSummaryFields summary;
  ui::frame_metrics::Sample frame;
  output_framerate::OutputIdentity output;
  std::optional<MonitorStreamlineGroup> streamline;
  std::optional<uint32_t> displayed_multiplier;
  std::optional<fg::xefg::StatusSnapshot> xefg_status;
  std::array<uint64_t, 3> adaptive_sources{};
  std::string execution;
  unsigned warnings = 0;
  uint64_t key = 0;
  uint64_t edit_reuse_revision = 0;
  int64_t sampled_ns = 0;
  int64_t attempted_ns = 0;
  int64_t valid_until_ns = INT64_MAX;
  bool complete = false;
  bool chain_available = false;
  uint64_t refreshes = 0;
  uint64_t deferred = 0;
};
inline thread_local MonitorSnapshot monitor_snapshot;
inline constexpr int64_t kMonitorRefreshNs = 100'000'000;
inline constexpr int64_t kIndependentHeadlineRefreshNs = 250'000'000;
inline uint64_t ui_monitor_seen_epoch = UINT64_MAX;
inline int ui_monitor_drawn_frame = -1;
inline uint64_t ui_monitor_hidden_requests = 0;
inline bool ui_monitor_was_interactive = false;
inline bool ui_monitor_saved_detailed = false;
inline bool ui_monitor_saved_minimal = false;
inline uint64_t ui_monitor_save_batches = 0;

struct MonitorHistoryRuntime {
  ui::MonitorHistory values;
  bool active = false;
  bool needs_baseline = true;
  bool reset_cursor = false;
  uint64_t epoch = UINT64_MAX;
  uint64_t configuration = UINT64_MAX;
  uint64_t session = UINT64_MAX;
  uint64_t consumed = 0;
  std::array<gpu_timers::Stats, 3> latest{};
  std::array<gpu_timers::Stats, 3> contracts{};
  std::array<uint64_t, 3> summed{};
};
inline thread_local MonitorHistoryRuntime monitor_history;

struct MonitorCadence {
  const reshade::api::effect_runtime* owner = nullptr;
  output_framerate::OutputIdentity output;
  output_framerate::OutputIdentity output_registration;
  int frame = -1;
  uint64_t epoch = 0;
  unsigned samples = 0;
  int64_t first_ns = 0;
  int64_t last_ns = 0;
  std::optional<double> formatted_display_rate;
  std::array<std::optional<double>, 4> metric_values{};
  std::array<std::string, 4> metric_text{};
  ui::instruments::Snapshot instrument_receipt;
  output_framerate::OutputIdentity power_registration;
  const reshade::api::device* power_device = nullptr;
  uint64_t power_luid = 0;
  bool power_requested = false;
  std::string text;
  ui::frame_metrics::Sample selected;
  uint64_t recorded_interval = 0;
  uint64_t recorded_chain = 0;
  bool recorded_hardware = false;
  output_framerate::OutputIdentity native_registration;
  uintptr_t native_address = 0;
  output_framerate::MonitorPresenterSample independent_rates;
  output_framerate::OutputIdentity independent_registration;
  uintptr_t independent_frontend = 0;
  bool independent_xefg = false;
  bool independent_vfg = false;
  std::optional<MonitorStreamlineGroup> streamline;
  int64_t streamline_ns = 0;
  int64_t fsr_pacing_ns = 0;
  const char* fg_algorithm = nullptr;
  int64_t fg_algorithm_ns = 0;
  uint32_t game_algorithm_multiplier = 0;
  struct VfgSample {
    uint64_t generation = 0;
    int64_t observed_ns = 0;
    uint32_t multiplier = 0;
  } vfg;
  struct XeFGSample {
    bool dynamic = false;
    bool confirms_groups = false;
    uint32_t multiplier = 0;
    bool base_only = false;
    bool streamline_hosted = false;
  } xefg;
  struct PacingSample {
    uintptr_t frontend = 0;
    uint64_t generation = 0;
    uint64_t reset = 0;
    int64_t sampled_ns = 0;
    temporal_backend::PacingOwner owner = temporal_backend::PacingOwner::UNCONFIRMED;
  } pacing;
  output_framerate::OutputIdentity headline_output;
  uint64_t headline_generation = 0;
  int64_t headline_sampled_ns = 0;
  std::optional<double> headline_rate;
  const char* fps_label = "Game FPS";
  const char* fps_tip = ui::frame_metrics::SourceTip(ui::frame_metrics::Source::NONE);

  void ClearIndependentOutput() {
    independent_rates = {};
    independent_registration = {};
    independent_frontend = 0;
    independent_xefg = false;
    independent_vfg = false;
    streamline.reset();
    streamline_ns = 0;
    fsr_pacing_ns = 0;
    fg_algorithm = nullptr;
    fg_algorithm_ns = 0;
    game_algorithm_multiplier = 0;
    vfg = {};
    xefg = {};
    pacing = {};
  }

  void SamplePacingOwner(uintptr_t frontend, uint64_t generation, uint64_t reset,
                         temporal_backend::PacingOwner observed, int64_t now) {
    // Only switches between confirmed owners need the display debounce.
    // After invalidation the next valid receipt can restore attribution immediately.
    const auto unknown = temporal_backend::PacingOwner::UNCONFIRMED;
    if (pacing.frontend != frontend || pacing.generation != generation || pacing.reset != reset
        || observed == unknown || pacing.owner == unknown
        || now < pacing.sampled_ns || now - pacing.sampled_ns >= kIndependentHeadlineRefreshNs) {
      pacing = {frontend, generation, reset, now, observed};
    }
  }

  static bool HasGameBaseRate(const output_framerate::Snapshot& output) {
    return output.available && output.source == output_framerate::Source::PRESENT
        && std::isfinite(output.fps) && output.fps > 0.;
  }

  void FormatRate(const output_framerate::Snapshot& output, const ui::frame_metrics::Sample& frame_sample,
                  std::optional<double> rate = {}, bool independent = false) {
    formatted_display_rate.reset();
    text.clear();
    fps_label = "Game FPS";
    fps_tip = ui::frame_metrics::SourceTip(ui::frame_metrics::Source::NONE);
    const bool xefg_reported = output.available && output.output.view != 0 && !output.fg_off
        && output.source == output_framerate::Source::XEFG_STATUS
        && std::isfinite(output.fps) && output.fps >= 0.;
    double fps = 0.;
    if (independent) {
      fps_label = "Submitted FPS";
      fps_tip = "Physically accepted FPS";
      if (!rate.has_value()) return;
      fps = *rate;
    } else if (rate && std::isfinite(*rate) && *rate > 0.) {
      fps = *rate;
      fps_label = "Displayed output FPS";
      fps_tip = "Displayed output FPS";
    } else if (xefg_reported) {
      // The scoped proxy's successful SDK counts include base and generated
      // frames. This is neither a requested multiplier nor a scanout rate.
      fps = output.fps;
      fps_label = "Submitted FPS";
      fps_tip = output_framerate::SourceText(output.source);
    } else if (HasGameBaseRate(output)) {
      fps = output.fps;
      fps_tip = output_framerate::SourceText(output.source);
    } else if (frame_sample.valid && frame_sample.source == ui::frame_metrics::Source::PRESENT) {
      fps = frame_sample.Fps();
      fps_tip = ui::frame_metrics::SourceTip(frame_sample.source);
    }
    if (std::isfinite(fps) && (fps > 0. || ((independent || xefg_reported) && fps == 0.))) {
      char value[32];
      std::snprintf(value, sizeof(value), "%.0f", fps);
      text = value;
    }
  }
  // Keep the previous source's own label if display events are missing, stale, or ambiguous.
  bool ApplyDisplayMeasurement(const presentmon::Metrics& measurement) {
    if (!measurement.attributed || !measurement.fresh || measurement.ambiguous || !measurement.fps) return false;
    if (formatted_display_rate != measurement.fps) {
      FormatRate({}, {}, measurement.fps);
      formatted_display_rate = measurement.fps;
    }
    fps_label = measurement.hardware_only ? "Displayed output FPS" : "OS FPS";
    fps_tip = measurement.hardware_only ? "PresentMon: hardware display timing" : "PresentMon: OS display timing";
    return true;
  }
  void FormatHeadlineRate(const output_framerate::Snapshot& output, const ui::frame_metrics::Sample& frame_sample,
      std::optional<double> accepted, bool independent, output_framerate::OutputIdentity identity,
      uint64_t generation, int64_t now) {
    if (!independent || !accepted || !std::isfinite(*accepted) || *accepted < 0.) {
      headline_rate.reset();
      FormatRate(output, frame_sample, {}, independent);
      return;
    }
    if (!identity || !headline_rate || identity != headline_output || generation != headline_generation
        || now < headline_sampled_ns || now - headline_sampled_ns >= kIndependentHeadlineRefreshNs) {
      headline_output = identity;
      headline_generation = generation;
      headline_sampled_ns = now;
      headline_rate = accepted;
    }
    FormatRate(output, frame_sample, headline_rate, true);
  }

};
inline thread_local MonitorCadence monitor_cadence;

// Keep application Present cadence distinct from the externally observed display.
inline void UpdateMonitorCadence(reshade::api::effect_runtime* runtime) {
  const auto owner = monitor_runtime.load();
  if (runtime != nullptr && owner != nullptr && runtime != owner) return;
  const auto now = SteadyNowNs();
  const auto epoch = monitor_history_epoch.load();
  auto& cadence = monitor_cadence;
  if (runtime == nullptr || cadence.owner != runtime || cadence.epoch != epoch) {
    if (runtime == nullptr || cadence.owner != runtime) monitor_history.values.ClearCadence();
    cadence = {.owner = runtime, .epoch = epoch, .first_ns = now};
  }
  if (runtime == nullptr || cadence.frame == ImGui::GetFrameCount()) return;
  // Keep the registration proved by this exact HUD backbuffer alongside
  // the resolved rate view, which can have a different SDK identity.
  cadence.output_registration = MatchRuntimePresentOwner(runtime).owner;
  cadence.output = output_framerate::ResolveRegisteredPresentOutput(cadence.output_registration);
  cadence.frame = ImGui::GetFrameCount();
  cadence.last_ns = now;
  ++cadence.samples;
  const ui::frame_metrics::Identity target{
      .device = reinterpret_cast<uint64_t>(runtime->get_device()),
      .surface = (runtime->get_back_buffer_count() != 0 ? runtime->get_back_buffer(0).handle : 0),
      .runtime = reinterpret_cast<uint64_t>(runtime), .epoch = epoch,
      .configuration = configuration_generation.load()};
  ui::frame_metrics::Sample selected;
  {
    std::unique_lock lock(present_metrics.mutex, std::try_to_lock);
    if (lock.owns_lock()) {
      if (present_metrics.target != target) {
        present_metrics.target = target;
        present_metrics.stream.Reset(ui::frame_metrics::Source::PRESENT, target);
      }
      selected = present_metrics.stream.Read(now);
    } else if (cadence.selected.identity == target && now >= cadence.selected.time_ns
               && now - cadence.selected.time_ns <= ui::frame_metrics::Stream::STALE_NS) {
      selected = cadence.selected;
    }
  }
  cadence.selected = selected;
}

inline uint64_t MonitorSnapshotKey(const output_framerate::OutputIdentity& output = {}) {
  uint64_t key = 1469598103934665603ULL;
  const auto mix = [&](uint64_t value) { key = (key ^ value) * 1099511628211ULL; };
  mix(monitor_observation_epoch.load());
  mix(monitor_settings_epoch.load(std::memory_order_acquire));
  mix(configuration_generation.load());
  mix(profile_commit_epoch.load());
  mix(profile_reload_epoch.load());
  mix(enabled.load());
  mix(nr_adaptive_enabled.load());
  mix(edit_reuse_enabled.load());
  mix(reinterpret_cast<uintptr_t>(monitor_runtime.load()));
  mix(hook_point.load());
  mix(stack_passes.load());
  mix(stage_source_rr.load());
  mix(health_active_mask.load());
  mix(nr_runtime_fault.load());
  mix(history_reset_epoch.load());
  if (output.view != 0) {
    mix(fg::xefg::Enabled(output));
  } else if (output) {
    mix(output_framerate::NativeBindingGeneration(output));
    mix(output_framerate::NativeMode(output).value_or(UINT32_MAX));
  }
  mix(ui_language_choice.load());
  return key;
}

struct MonitorEditReuseResult {
  EditReuseDelivery delivery = EditReuseDelivery::NONE;
  EditReuseBlock reason = EditReuseBlock::NONE;
  PresentEditReuseRejection rejection = PresentEditReuseRejection::NONE;
};

inline MonitorEditReuseResult ReadDeliveredEditReuse(
    const std::array<EditReuseMonitorFrame, 2>& frames, uint64_t source_generation,
    uint64_t sequence, stage_plan::Stage stage, int64_t now,
    uint64_t delivery_epoch = 0, int64_t rejected_ns = 0) {
  const auto is_current = [&](const EditReuseMonitorFrame& frame) {
    return frame.stage == stage && frame.source_generation == source_generation
        && frame.configuration == configuration_generation.load() && frame.reset_epoch == history_reset_epoch.load()
        && (delivery_epoch == 0 || frame.delivery_epoch == delivery_epoch) && frame.recorded_ns > rejected_ns
        && frame.sequence != 0 && frame.sequence <= sequence && sequence - frame.sequence <= 1
        && now >= frame.recorded_ns
        && now - frame.recorded_ns <= ui::RecentHealthWindow::kStaleNs;
  };
  const auto delivered = [](const EditReuseMonitorFrame& frame) {
    if (frame.borrowed_delivery != nullptr) {
      return *frame.borrowed_delivery == adaptive_resolution::DeliveryReceipt::DELIVERED;
    }
    if (frame.handed_off) return true;
    if (frame.recording == nullptr || !frame.recording->submitted.load()) return false;
    std::lock_guard lock(submission::tracker_mutex);
    if (frame.recording->completed_healthy) return true;
    const auto list = submission::tracked_lists.find(frame.recording->list);
    if (list == submission::tracked_lists.end()) return false;
    const auto generation = list->second.generations.find(frame.recording->generation);
    if (generation == list->second.generations.end()) return false;
    return std::ranges::any_of(generation->second.submissions, &submission::GenerationSubmission::CanSupplyContents);
  };
  const auto& latest = frames[0];
  const auto& previous = frames[1];
  if (!is_current(latest)) return {};
  if (latest.delivery == EditReuseDelivery::NONE) return {.reason = latest.reason};
  const bool latest_delivered = delivered(latest);
  if (latest.borrowed_delivery != nullptr && !latest_delivered) return {};
  if (latest_delivered && latest.delivery != EditReuseDelivery::REFRESH) {
    return {.delivery = latest.delivery, .reason = latest.reason};
  }
  if (is_current(previous) && delivered(previous) && previous.sequence + 1 == latest.sequence
      && previous.device == latest.device && previous.output_width == latest.output_width
      && previous.output_height == latest.output_height && previous.delivery_epoch == latest.delivery_epoch
      && (!latest_delivered || previous.delivery == EditReuseDelivery::REUSED)) {
    return {.delivery = previous.delivery, .reason = previous.reason};
  }
  return {};
}

template <typename MatchesRuntime>
inline MonitorEditReuseResult ReadMonitorPresentEditReuse(const void* device, const std::vector<const void*>& buffers,
    int64_t now, const MatchesRuntime& matches_runtime) {
  if (device == nullptr || buffers.empty() || std::ranges::find(buffers, nullptr) != buffers.end()) return {};
  const PresentStream* selected = nullptr;
  for (const auto& [_, stream] : present_streams) {
    if (stream.mixed_device != device || !std::ranges::equal(stream.mixed_buffers, buffers)) continue;
    if (selected != nullptr) return {};
    selected = &stream;
  }
  if (selected == nullptr) return {};
  const auto generation = selected->base_frame_epoch;
  const auto& attempt = selected->edit_reuse_monitor;
  const bool attempt_current = attempt.rejected_ns > 0 && attempt.generation == generation && attempt.device == device
      && attempt.configuration == configuration_generation.load() && attempt.reset_epoch == history_reset_epoch.load()
      && std::ranges::find(buffers, attempt.backbuffer) != buffers.end();
  if (attempt_current && attempt.reason != PresentEditReuseRejection::NONE) return {.rejection = attempt.reason};
  if (generation == 0) return {};

  const FeatureState* source = nullptr;
  for (const auto& [handle, feature] : features) {
    const auto& latest = feature.edit_reuse_monitor[0];
    if (latest.delivery_epoch != generation || !EditReuseSourceConfirmed(handle, feature) || !matches_runtime(latest)) continue;
    if (source != nullptr) return {};
    source = &feature;
  }
  if (source == nullptr) return {};
  return ReadDeliveredEditReuse(source->edit_reuse_monitor, source->source_generation, source->sr_sequence,
      stage_plan::Stage::PRESENT, now, generation, attempt_current ? attempt.rejected_ns : 0);
}

// Called with runtime_mutex held. Only the consumer of this output can
// confirm delivery; a model result or session rate cannot.
inline MonitorDelivery ReadSelectedMonitorDelivery(const output_framerate::OutputIdentity& output,
    const stage_plan::Group& group, int64_t now) {
  if (group.count == 0 || !output_framerate::IsCurrentOutput(output)) return {};
  const auto configuration = configuration_generation.load();
  const auto reset_epoch = history_reset_epoch.load();
  const auto fence_done = [](ID3D12Fence* fence, uint64_t value) {
    if (fence == nullptr || value == 0) return false;
    const auto completed = fence->GetCompletedValue();
    return completed != UINT64_MAX && completed >= value;
  };
  const auto completed_native_recording = [&](const fg_service::NativeWorkerMonitorColor& sample) {
    const auto& recording = *sample.recording;
    std::lock_guard lock(submission::tracker_mutex);
    if (const auto list = submission::tracked_lists.find(recording.list); list != submission::tracked_lists.end()) {
      if (const auto found = list->second.generations.find(recording.generation);
          found != list->second.generations.end()) {
        const auto& generation = found->second;
        if (generation.status.get() != &recording || generation.unreserved_submissions != 0
            || generation.submissions.size() != 1
            || std::ranges::find(generation.uses, sample.marker) == generation.uses.end()) return false;
        const auto& submission = generation.submissions.front();
        return submission.healthy_native_forward && submission.CanSupplyContents()
            && fence_done(submission.fence.fence, submission.value);
      }
    }
    // A later recording can legitimately reuse this scratch texture. Read
    // the submitted generation's retained receipt, not other uses of its address.
    return recording.completed_healthy && recording.completed_native_forward && recording.completed_submission_count == 1
        && std::ranges::find(recording.completed_uses, sample.marker) != recording.completed_uses.end();
  };
  MonitorDelivery result;
  const auto xefg_status = (output.view != 0 ? fg::xefg::ReadStatus(output) : std::nullopt);
  if (output.view == 0 && output_framerate::NativeMode(output).value_or(0) == 0) {
    const auto owner = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
    if (owner != present_streams.end()) {
      const auto& receipt = owner->second.ordinary_monitor_delivery;
      if (receipt.frame.pass_begin == group.begin && receipt.frame.pass_count == group.count
          && CurrentMonitorDelivery(receipt, output, configuration, reset_epoch, receipt.frame, now)) {
        result = receipt;
      }
    }
  }
  for (const auto& [key, stream] : fg_service::streams) {
    auto receipt = stream.monitor_delivery;
    const auto& frame = stream.base_frame_clock.frame;
    const bool paired = stream.base_frame_clock.complete && frame.pass_begin == group.begin && frame.pass_count == group.count
        && CurrentMonitorDelivery(receipt, output, configuration, reset_epoch, frame, now);
    if (key.first) {
      const auto owner = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
      if (owner == present_streams.end() || owner->second.output != output || output.view != 0
          || key.second != reinterpret_cast<uintptr_t>(&owner->second) || output_framerate::NativeMode(output) == 0) continue;
      if (!paired || receipt.consumer != MonitorConsumer::NATIVE_FG
          || stream.native_options_generation != owner->second.native_options_revision
          || stream.native_pending_parameters != nullptr || stream.native_pair_discarded || stream.native_pair_replayed
          || !fence_done(stream.native_pair_completion.fence, stream.native_pair_completion_value)) {
        receipt = {};
        const auto binding = output_framerate::CurrentNativeBindingGeneration(output);
        if (!binding.has_value()) continue;
        for (const auto& sample : stream.native_worker_monitor_colors) {
          const auto& delivered = sample.delivery;
          const auto& submitted = delivered.frame;
          if (sample.recording == nullptr || sample.marker == nullptr || sample.binding_generation != *binding
              || sample.output_options_revision != owner->second.native_options_revision
              || submitted.generation != output.generation
              || submitted.pass_begin != group.begin || submitted.pass_count != group.count
              || now - delivered.accepted_ns > kNativeFgDisplayContinuityNs
              || !CurrentMonitorDelivery(delivered, output, configuration, reset_epoch, submitted, now)
              || delivered.accepted_ns <= receipt.accepted_ns) continue;
          if (completed_native_recording(sample)) {
            receipt = delivered;
          }
        }
        if (receipt.consumer == MonitorConsumer::NONE) continue;
      }
    } else {
      if (!xefg_status || !xefg_status->owned || xefg_status->output != output || xefg_status->epoch != stream.epoch
          || stream.service_stopped || stream.service_exit_pending || stream.fence == nullptr
          || !fg::xefg::ServiceContextCurrent(key.second, stream.epoch)) continue;
      const auto outcome = xefg_status->DisplayOutcome();
      if (outcome != fg::Result::SUBMITTED
          && !(xefg_status->recording && xefg_status->continuing_submission)) continue;
      const auto completed = stream.fence->GetCompletedValue();
      if (completed == UINT64_MAX) continue;
      receipt = {};
      for (const auto& sample : stream.xefg_monitor_colors) {
        const auto& accepted = sample.delivery;
        const auto& submitted = accepted.frame;
        const auto& pending = stream.pending_monitor_delivery.frame;
        if ((stream.awaiting_xefg_delivery && present_frame_policy::Known(pending)
                 && !present_frame_policy::SameSource(pending, submitted))
            || sample.fence_value == 0 || completed < sample.fence_value
            || accepted.consumer != MonitorConsumer::XE_FG || submitted.source != key.second
            || submitted.generation != stream.epoch || submitted.pass_begin != group.begin || submitted.pass_count != group.count
            || !CurrentMonitorDelivery(accepted, output, configuration, reset_epoch, submitted, now)
            || submitted.sequence <= receipt.frame.sequence) continue;
        receipt = accepted;
      }
      if (receipt.consumer == MonitorConsumer::NONE) continue;
    }
    if (result.consumer != MonitorConsumer::NONE) return {};
    result = receipt;
  }
  return result;
}

inline bool CurrentSelectedMonitorSample(const gpu_timers::Stats& sample, const stage_plan::Group& group,
    const output_framerate::OutputIdentity& output, int64_t now, const gpu_comparison::Identity& settings) {
  return output && sample.identity.display_output_generation == output.generation
      && CurrentCompletedGroup(sample, group, now, &settings);
}

inline bool ReadVideoCompletion(const stage_plan::Group& group, const output_framerate::OutputIdentity& output,
    int64_t now, const gpu_comparison::Identity& settings, gpu_timers::Stats* proof) {
  if (!output || group.stage != stage_plan::Stage::PRESENT || group.count < 2 || !video::OwnsNr()) return false;
  const auto owner = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
  if (owner == present_streams.end() || owner->second.application_output != output) return false;
  const auto split = owner->second.video_completion.lock();
  if (!split || split->output != output || split->reset_epoch != history_reset_epoch.load()
      || split->split != sr::video::passes_before.load() || split->count != group.count
      || !output_framerate::IsCurrentOutput(output)) return false;
  split->Poll(now);
  if (!CurrentSelectedMonitorSample(split->completed, group, output, now, settings)) return false;
  *proof = split->completed;
  return true;
}

inline void InvalidateMonitorDisplay(const std::optional<fg::xefg::StatusSnapshot>& xefg) {
  auto& cached = monitor_snapshot;
  auto pending = ProjectSelectedCardInputs(
      {.verdict = ComputeNrVerdict(CollectFunnelInputs(xefg))}, xefg.has_value(), nullptr, {}, {}, xefg);
  cached.verdict = pending.verdict;
  cached.inputs = pending;
  pending.runtime_fault = static_cast<ui::RuntimeFault>(nr_runtime_fault.load());
  cached.card = ui::ComputeStatusCard(pending);
  if (cached.card.tone == ui::CardTone::kGood || cached.card.title[0] == 0) {
    ui::card_internal::Set(cached.card, ui::CardId::kStarting, ui::CardTone::kIdle, ui::CardGlyph::kWaiting,
        "Checking Neural Rendering", "Waiting for a fresh GPU result for the current settings.");
  }
  cached.execution = ui::Tr("Execution stage pending confirmation");
  cached.monitor = {.card = cached.card};
  if (!sr::enabled.load(std::memory_order_relaxed)) cached.monitor.sr_state = ui::MonitorFeatureState::OFF;
  cached.summary = {};
  cached.summary.fg = "—";
  cached.complete = false;
  cached.chain_available = false;
  cached.valid_until_ns = INT64_MAX;
}

inline void NotifyCompletedModelAdjustments(int64_t now) {
  RuntimeTryLock lock(runtime_mutex);
  if (!lock.owns_lock()) return;
  const auto plan = RequestedStagePlan();
  gpu_comparison::Identity current_identity;
  if (gpu_timers::comparison_settings != nullptr) gpu_timers::comparison_settings(&current_identity);
  for (size_t stage = 0; plan.valid && stage < stage_telemetry.size(); ++stage) {
    const gpu_timers::Stats* latest = nullptr;
    for (const auto* completed : {&gpu_timers::execution_stats[stage], &gpu_timers::stage_stats[stage],
             &gpu_timers::completed_stats[stage]}) {
      if (!CurrentGpuSample(*completed, now, &current_identity)
          || gpu_timers::StageIndex(completed->path) != stage) continue;
      if (latest == nullptr || completed->sequence > latest->sequence) latest = completed;
    }
    if (latest == nullptr) continue;
    for (const auto& pass : latest->passes) {
      if (pass.state != gpu_timers::SampleState::VALID || pass.id >= plan.pass_count
          || static_cast<size_t>(plan.effective[pass.id]) != stage
          || pass.width == 0 || pass.height == 0) continue;
      const uint32_t requested = (pass.id == 0 || pass_preset[pass.id - 1].load() == 0
          ? preset.load() : pass_preset[pass.id - 1].load());
      NotifyModelRequestAdjustment(nr_model::PresetName(requested), nr_model::PresetName(pass.model), pass.id);
    }
  }
}

#if defined(IMGUI_ENABLE_TEST_ENGINE)
inline void (*monitor_snapshot_before_lock)() = nullptr;
#endif

inline double MonitorSdkOutputEstimate(const output_framerate::Snapshot& rate) {
  using output_framerate::Source;
  if (!rate.available || (rate.source != Source::XEFG_STATUS && rate.source != Source::NATIVE_STATE)
      || !std::isfinite(rate.fps) || rate.fps <= 0.) return 0.;
  return rate.fps;
}

inline ui::MonitorOutputRates ReadIndependentMonitorRates(const output_framerate::PresenterCadence& cadence, int64_t now) {
  return {.displayed = cadence.displayed.Read(now), .submitted = cadence.submitted.Read(now),
          .accepted_multiplier = cadence.accepted.Read(now), .independent_attached = true};
}

inline std::string SceneUsage(const scene_feed::Snapshot& snapshot, int64_t now, std::string* summary = nullptr) {
  if (summary) summary->clear();
  if (!snapshot.frame.output || now < snapshot.observed_ns || now - snapshot.observed_ns > kPresentGuideMaxAgeNs) return {};
  // Only actual readers belong in the monitor. An earlier completed base
  // can still be the most recent delivery when this frame begins.
  constexpr std::array readers{"NR", "SR", "FG"};
  std::string usage;
  struct Pair {
    scene_feed::Source motion, depth;
    std::string readers;
  };
  std::array<Pair, readers.size()> pairs{};
  size_t pair_count = 0;
  for (size_t index = 0; index < readers.size(); ++index) {
    const auto reader = static_cast<scene_feed::Consumer>(index);
    const auto* receipt = SceneReaderReceipt(snapshot, reader, now);
    if (!receipt) continue;
    if (summary) {
      auto existing = std::find_if(pairs.begin(), pairs.begin() + pair_count, [&](const Pair& pair) {
        return pair.motion == receipt->motion && pair.depth == receipt->depth;
      });
      if (existing == pairs.begin() + pair_count) {
        pairs[pair_count++] = {receipt->motion, receipt->depth, readers[index]};
      } else {
        existing->readers += "/";
        existing->readers += readers[index];
      }
    }
    if (!usage.empty()) usage += "\n";
    usage += readers[index];
    usage += "  ";
    usage += ui::Tr("Motion");
    usage += " ";
    usage += SceneSourceLabel(receipt->motion);
    usage += " · ";
    usage += ui::Tr("Depth");
    usage += " ";
    usage += SceneSourceLabel(receipt->depth);
  }
  if (snapshot.plan.availability == scene_feed::Availability::LOST) {
    if (!usage.empty()) usage += "\n";
    usage += ui::Tr("Input lost");
    if (summary) *summary = ui::Tr("Input lost");
  } else if (usage.empty() && snapshot.plan.availability == scene_feed::Availability::INSUFFICIENT) {
    if (summary) *summary = ui::Tr("Waiting for evidence");
    return ui::Tr("Waiting for evidence");
  }
  if (summary) {
    for (size_t index = 0; index < pair_count; ++index) {
      if (!summary->empty()) *summary += " · ";
      *summary += pairs[index].readers + ": " + SceneSourceLabel(pairs[index].motion)
          + "/" + SceneSourceLabel(pairs[index].depth);
    }
  }
  return usage;
}

inline const MonitorSnapshot& RefreshMonitorSnapshot(bool need_monitor,
    const std::optional<fg::xefg::StatusSnapshot>* observed_xefg = nullptr, bool include_chain = true) {
  auto& cached = monitor_snapshot;
  auto now = SteadyNowNs();
  auto& cadence = monitor_cadence;
  const auto owner = monitor_runtime.load();
  const auto epoch = monitor_history_epoch.load();
  const auto carrier = presentmon::client::CarrierOutput::Current();
  const auto& frame = cadence.selected;
  const bool frame_current = !carrier.output_pid && frame.valid && now >= frame.time_ns
      && now - frame.time_ns <= ui::frame_metrics::Stream::STALE_NS
      && frame.identity.runtime == reinterpret_cast<uint64_t>(owner)
      && frame.identity.epoch == epoch
      && frame.identity.configuration == configuration_generation.load();
  cached.frame = frame;
  cached.frame.valid = frame_current;
  const auto matched_output = (cadence.owner == owner && cadence.epoch == epoch
      ? cadence.output : output_framerate::OutputIdentity{});
  auto output_rate = output_framerate::Read(matched_output, now);
  const auto& output = output_rate.output;
  auto scene_output = output;
  const bool adaptive_sizing = nr_adaptive_enabled.load();
  std::array<uint64_t, 3> adaptive_sources{};
  if (adaptive_sizing && output) {
    for (size_t stage = 0; stage < adaptive_sources.size(); ++stage) {
      adaptive_sources[stage] = CopyAdaptiveStatus(output, static_cast<stage_plan::Stage>(stage), now)
          .display_source_generation;
    }
  }
  ui::MonitorOutputRates output_rates{.sdk_estimate = MonitorSdkOutputEstimate(output_rate)};
  std::optional<MonitorStreamlineGroup> streamline;
  const auto fsr_applied = [](const auto& receipt) {
    using temporal_backend::ffx_pacing::Result;
    return receipt && (receipt->result == Result::APPLIED || receipt->result == Result::UNCHANGED);
  };
  bool fsr_pacing = false;
  bool native_xefg_pacing = false;
  const char* confirmed_algorithm = nullptr;
  bool sdk_headline = false;
  bool read_accepted_dxgi = false;
  std::optional<vk::PresentDlaaReceipt> vulkan_dlaa;
  output_framerate::OutputIdentity headline_output;
  uint64_t headline_generation = 0;
  const bool fg_requested = independent_fg_enabled.load(std::memory_order_relaxed) != 0;
  const bool sr_requested = need_monitor && sr::enabled.load(std::memory_order_relaxed);
  const auto vfg_confirmed = [&] {
    const auto& vfg = cadence.vfg;
    return vfg.multiplier > 0 && vfg.observed_ns > 0 && now >= vfg.observed_ns
        && now - vfg.observed_ns <= output_framerate::PresenterCadence::STALE_NS;
  };
  const auto independent_registration = (output.view == 0 ? output : cadence.output_registration);
  if (!output || !independent_registration || cadence.independent_registration != independent_registration
      || cadence.independent_rates.output != output) {
    cadence.ClearIndependentOutput();
  }
  if (owner != nullptr) {
    const auto* device = owner->get_device();
    if (device != nullptr && device->get_api() == reshade::api::device_api::vulkan && owner->get_back_buffer_count() != 0) {
      const auto observation = vk::ReadPresentOutputReceipt(reinterpret_cast<VkDevice>(device->get_native()),
          reinterpret_cast<VkImage>(owner->get_current_back_buffer().handle));
      scene_output = observation.output_identity;
      if (observation.independent_attached && (observation.mfg ? vk::VulkanFgRequested() : vk::VulkanFsrRequested())) {
        output_rates = {.submitted = observation.submitted_fps, .accepted_multiplier = observation.accepted_multiplier,
                        .independent_attached = true};
        fsr_pacing = !observation.mfg && observation.generated_submitted && fsr_applied(observation.ffx_pacing);
        if (observation.generated_submitted) {
          if (!observation.mfg) {
            confirmed_algorithm = "AMD FSR FG";
          } else if (observation.mfg_model && *observation.mfg_model < ui::independent_fg_panel::kDlssMfgModels.size()) {
            confirmed_algorithm = ui::independent_fg_panel::kDlssMfgModels[*observation.mfg_model];
          }
        }
        if (observation.mfg && observation.mfg_live_rate) {
          streamline = MonitorStreamlineGroup::FromRate(observation.mfg_rate);
          sdk_headline = true;
        }
      }
      output_rates.accepted_output_owner = observation.accepted_output_owner;
      output_rates.accepted_output_fps = observation.accepted_output_fps;
      headline_output = observation.accepted_output_identity;
      if (sr_requested) vulkan_dlaa = observation.dlaa;
    } else if (independent_registration) {
      {
        RuntimeTryLock lock(runtime_mutex);
        if (lock.owns_lock()) {
          const auto stream = present_streams.find(reinterpret_cast<const void*>(independent_registration.swapchain));
          if (stream != present_streams.end() && stream->second.application_output == output && stream->second.temporal_fg_owner) {
            cadence.independent_rates = {.output = output, .cadence = stream->second.temporal_fg_cadence, .read_ns = now};
            cadence.independent_registration = independent_registration;
            if (cadence.independent_frontend != stream->second.temporal_registered_frontend) {
              cadence.headline_rate.reset();
            }
            cadence.independent_frontend = stream->second.temporal_registered_frontend;
            const auto& actual = stream->second.temporal_fg_ui;
            const auto& ffx = stream->second.temporal_ffx_pacing;
            // The DXGI FSR writer publishes a successful same-source read and
            // scheduling receipt, not the VFG-specific generated_submitted bit.
            cadence.fsr_pacing_ns = actual.owner == ui::independent_fg_panel::Owner::NEXUS_FSR
                && actual.first_color_read_submitted && actual.generation_scheduled
                && fsr_applied(ffx) && ffx->application_generation != 0
                && ffx->application_generation == stream->second.temporal_fg_cadence.application_generation
                ? stream->second.temporal_fg_status_ns : 0;
            cadence.streamline = MonitorStreamlineGroup::FromIndependent(
                actual, stream->second.temporal_fg_status == temporal_backend::WindowResult::DISABLED);
            const bool dlss_mfg = cadence.streamline.has_value();
            const bool vfg_streamline = actual.UsesVfgStreamline();
            if (dlss_mfg) cadence.streamline_ns = stream->second.temporal_fg_status_ns;
            cadence.independent_xefg = (dlss_mfg && !vfg_streamline) || actual.owner == ui::independent_fg_panel::Owner::NEXUS_XEFG;
            cadence.independent_vfg = vfg_streamline || actual.owner == ui::independent_fg_panel::Owner::NEXUS_VFG;
            const auto& vfg = stream->second.temporal_vfg_status;
            const auto vfg_generation = (cadence.independent_vfg && vfg ? vfg->generation : 0);
            if (cadence.vfg.generation != vfg_generation) {
              cadence.headline_rate.reset();
            }
            const bool dynamic_vfg = cadence.independent_vfg && !dlss_mfg && independent_vfg_dynamic.load(std::memory_order_relaxed) != 0;
            const auto multiplier = (vfg_streamline || dynamic_vfg ? actual.vfg_applied_multiplier.value_or(0)
                : vfg_generation != 0 && vfg->availability == temporal_backend::VfgAvailability::READY
                    && vfg->generated_presents != 0 ? vfg->multiplier : 0);
            cadence.vfg = {vfg_generation, stream->second.temporal_fg_status_ns, multiplier};
            // A VFG writer can publish its current group before the optional
            // live-rate interface is available. ObserveVfg already checked
            // the pacing owner and generation. Never replace a newer 1x or
            // unresolved SDK group with the cumulative generated count.
            if (vfg_streamline && !actual.dlss_rate && actual.generated_submitted && vfg_confirmed()) {
              cadence.streamline->delivered = multiplier;
            }
            const auto& facts = stream->second.temporal_xefg_ui;
            const bool dynamic_xefg = fg_requested && cadence.independent_xefg && !dlss_mfg
                && RequestedStandaloneXeFGSettings(false, facts && facts->initial_rate ? &*facts->initial_rate : nullptr).dynamic.enabled;
            const bool confirms_groups = cadence.independent_xefg && !dlss_mfg && facts && facts->live_rate;
            cadence.xefg = {.dynamic = dynamic_xefg,
                .confirms_groups = confirms_groups,
                .multiplier = confirms_groups ? facts->delivered_multiplier : (dynamic_xefg && facts ? facts->dynamic.applied : 0u),
                .base_only = confirms_groups ? facts->delivered_multiplier == 1 : (dynamic_xefg && facts && facts->dynamic.BaseOnly()),
                .streamline_hosted = dlss_mfg};
            // Current owner plus real generated work identifies the algorithm;
            // the selected menu model and accepted creation alone do not.
            using Owner = ui::independent_fg_panel::Owner;
            cadence.fg_algorithm = nullptr;
            cadence.game_algorithm_multiplier = 0;
            const bool scheduled = actual.first_color_read_submitted && actual.generation_scheduled;
            switch (actual.owner) {
              case Owner::NEXUS_FSR:
                if (scheduled) { cadence.fg_algorithm = "AMD FSR FG"; }
                break;
              case Owner::NEXUS_XEFG:
                if (scheduled || (confirms_groups && cadence.xefg.multiplier > 1)) {
                  cadence.fg_algorithm = "XeSS-FG";
                }
                break;
              case Owner::NEXUS_VFG:
                if (vfg_confirmed() && cadence.vfg.multiplier > 1) { cadence.fg_algorithm = "NVIDIA VFG"; }
                break;
              case Owner::NEXUS_DLSS_MFG:
                if (actual.dlss && actual.dlss->model < ui::independent_fg_panel::kDlssMfgModels.size()
                    && cadence.streamline && !cadence.streamline->disabled && cadence.streamline->delivered > 1) {
                  cadence.fg_algorithm = ui::independent_fg_panel::kDlssMfgModels[actual.dlss->model];
                }
                break;
              default: break;
            }
            cadence.fg_algorithm_ns = cadence.fg_algorithm ? stream->second.temporal_fg_status_ns : 0;
            if (need_monitor && fg_requested && cadence.independent_xefg && cadence.independent_frontend != 0) {
              const auto actual_owner = (dlss_mfg
                  ? actual.generation_scheduled ? temporal_backend::PacingOwner::STREAMLINE : temporal_backend::PacingOwner::UNCONFIRMED
                  : dynamic_xefg
                  ? facts && cadence.xefg.multiplier >= 2 ? facts->dynamic.first_owner : temporal_backend::PacingOwner::UNCONFIRMED
                  : facts ? facts->pacing_owner : temporal_backend::PacingOwner::UNCONFIRMED);
              cadence.SamplePacingOwner(cadence.independent_frontend, stream->second.temporal_fg_cadence.application_generation,
                  stream->second.temporal_fg_pacing_reset, actual_owner, now);
            } else if (need_monitor && fg_requested && cadence.independent_vfg && cadence.independent_frontend != 0) {
              cadence.SamplePacingOwner(cadence.independent_frontend, stream->second.temporal_fg_cadence.application_generation,
                  stream->second.temporal_fg_pacing_reset,
                  vfg_confirmed() && cadence.vfg.multiplier > 1 && stream->second.temporal_vfg_pacing.generation == vfg_generation
                      ? stream->second.temporal_vfg_pacing.owner : temporal_backend::PacingOwner::UNCONFIRMED, now);
            }
          } else if (stream != present_streams.end() && stream->second.application_output == output
                     && stream->second.temporal_fg_ui.owner == ui::independent_fg_panel::Owner::NEXUS_DLSS_MFG
                     && stream->second.temporal_fg_ui.dlss_game_streamline) {
            // The game owns its swapchain and clock. Its model observation
            // must agree with the current output's passive SDK receipt.
            cadence.ClearIndependentOutput();
            cadence.independent_registration = independent_registration;
            cadence.independent_rates.output = output;
            const auto& actual = stream->second.temporal_fg_ui;
            cadence.streamline = MonitorStreamlineGroup::FromRate(actual.dlss_rate.value_or(
                temporal_backend::dlss_mfg::LiveRateStatus{}));
            cadence.streamline_ns = stream->second.application_time_ns;
            // The shared-game observation only sets dlss after verified native
            // execution or a complete XeFG recording on this output. Its model
            // receipt is useful even when the SDK has no precise display count.
            if (actual.dlss && actual.dlss->model != 0 && actual.dlss->multiplier > 1
                && actual.dlss->model < ui::independent_fg_panel::kDlssMfgModels.size()) {
              cadence.fg_algorithm = ui::independent_fg_panel::kDlssMfgModels[actual.dlss->model];
              cadence.fg_algorithm_ns = stream->second.application_time_ns;
              cadence.game_algorithm_multiplier = actual.dlss->multiplier;
            }
          } else {
            cadence.ClearIndependentOutput();
          }
        }
      }
      // A busy runtime is not a transfer of ownership. The frontend publication
      // independently expires its measurement; retain the selected identity only.
      if ((cadence.streamline || cadence.fsr_pacing_ns || cadence.fg_algorithm || cadence.independent_vfg || cadence.xefg.dynamic || cadence.xefg.confirms_groups) && !fg_requested) {
        cadence.ClearIndependentOutput();
      }
      fsr_pacing = cadence.fsr_pacing_ns > 0 && now >= cadence.fsr_pacing_ns
          && now - cadence.fsr_pacing_ns <= output_framerate::PresenterCadence::STALE_NS;
      if (cadence.streamline) {
        streamline = cadence.streamline;
        if (cadence.streamline_ns <= 0 || now < cadence.streamline_ns
            || now - cadence.streamline_ns > output_framerate::PresenterCadence::STALE_NS) {
          streamline->submitted = 0;
          streamline->delivered = 0;
        } else if (!cadence.independent_frontend && streamline->delivered != output_rate.sdk_group_multiplier) {
          streamline->delivered = 0;
        }
      }
      if (cadence.fg_algorithm && cadence.fg_algorithm_ns > 0 && now >= cadence.fg_algorithm_ns
          && now - cadence.fg_algorithm_ns <= output_framerate::PresenterCadence::STALE_NS
          && (!streamline || (!streamline->disabled && streamline->delivered > 1
              && (!cadence.game_algorithm_multiplier || streamline->delivered == cadence.game_algorithm_multiplier)))) {
        confirmed_algorithm = cadence.fg_algorithm;
      }
      if (cadence.independent_frontend != 0 && cadence.independent_rates.output == output) {
        const auto* native = &cadence.independent_rates.cadence;
        output_rates = ReadIndependentMonitorRates(*native, now);
        if (cadence.independent_vfg) {
          // Async intake and physical submission advance independently. The configured
          // mode is confirmed by the presenter's first successful I in this generation.
          output_rates.accepted_multiplier = 0.;
          if (vfg_confirmed() && (!streamline || streamline->delivered == cadence.vfg.multiplier)) {
            output_rates.vfg_applied_multiplier = cadence.vfg.multiplier;
          }
        } else if (cadence.xefg.dynamic || cadence.xefg.confirms_groups) {
          output_rates.accepted_multiplier = 0.;
          if (cadence.xefg.multiplier >= 2) {
            output_rates.xefg_applied_multiplier = cadence.xefg.multiplier;
          }
          output_rates.xefg_base_only = cadence.xefg.base_only;
        }
        output_rates.accepted_output_owner = true;
        headline_output = output;
        headline_generation = native->application_generation;
        read_accepted_dxgi = true;
      }
    }
  }
  // Direct XeFG SDK output carries its own algorithm identity. A generic
  // native Streamline rate or requested count does not identify its model.
  if (!confirmed_algorithm && !output_rates.independent_attached && !streamline
      && output_rate.available && !output_rate.fg_off
      && output_rate.source == output_framerate::Source::XEFG_STATUS && output_rate.observed_multiplier > 1.) {
    confirmed_algorithm = ui::Tr("Native XeSS-FG");
    native_xefg_pacing = true;
  }
  bool confirmed_streamline_pacing = streamline && !streamline->disabled && (streamline->submitted || streamline->delivered);
  // A native SDK count identifies the group size, not the pacing implementation.
  if (!output_rates.independent_attached && !streamline
      && (output_rate.dynamic || output_rate.sdk_group_multiplier != 0)) {
    streamline = MonitorStreamlineGroup{output_rate.sdk_group_multiplier, output_rate.dynamic};
  }
  // Intake and SDK acknowledgements can cover different groups.
  if (streamline && output_rates.independent_attached) output_rates.accepted_multiplier = 0.;
  if (streamline && !output_rates.independent_attached && output_rate.sdk_group_multiplier != streamline->delivered) {
    output_rate.sdk_group_multiplier = 0;
  }
  if (!need_monitor || !fg_requested || (!cadence.independent_xefg && !cadence.independent_vfg)
      || cadence.independent_frontend == 0) {
    cadence.pacing = {};
  }
  std::optional<temporal_backend::PacingOwner> pacing_owner;
  if (cadence.pacing.frontend != 0) {
    pacing_owner = cadence.pacing.owner;
  }
  presentmon::client::Reading external;
  if (need_monitor && (monitor_requested.load(std::memory_order_relaxed) || MenuOpen()) && owner != nullptr
      && cadence.owner == owner && cadence.epoch == epoch) {
    const auto hwnd = reinterpret_cast<uintptr_t>(owner->get_hwnd());
    // App proxy addresses and Vulkan handles do not identify the native DXGI writer.
    if (cadence.native_registration != cadence.output_registration) {
      cadence.native_registration = cadence.output_registration;
      cadence.native_address = 0;
    }
    if (!cadence.native_address && !output_rates.independent_attached) {
      cadence.native_address = output_framerate::NativeSwapchain(cadence.output_registration, true);
    }
    const auto native_chain = output_rates.independent_attached ? 0 : cadence.native_address;
    // The monitor owner is the actual native presentation/processing
    // device (including the separately registered Carrier). Query identity
    // only when a power subscriber or its owner changes.
    const bool board_power = MonitorBoardDemand();
    if (board_power) {
      const auto* device = owner->get_device();
      if (!cadence.power_requested || cadence.power_device != device
          || cadence.power_registration != cadence.output_registration) {
        cadence.power_device = device;
        cadence.power_registration = cadence.output_registration;
        LUID luid{};
        cadence.power_luid = 0;
        if (device && device->get_property(reshade::api::device_properties::adapter_luid, &luid)) {
          cadence.power_luid = (static_cast<uint64_t>(static_cast<uint32_t>(luid.HighPart)) << 32) | luid.LowPart;
        }
      }
    }
    cadence.power_requested = board_power;
    external = presentmon::client::Observe({.chain = native_chain, .hwnd = hwnd, .epoch = epoch,
        .detailed = true, .carrier = carrier, .adapter_luid = board_power ? cadence.power_luid : 0,
        .board_power = board_power});
  }
  const auto& measured = external.metrics;
  if (need_monitor && MonitorInstrumentDemand()) {
    cadence.instrument_receipt.Update(measured, external.board_power);
  }
  // Native Streamline may acknowledge the recording but omit its exact SDK
  // display group. The same output's actual display receipt can confirm that
  // recorded model/count, without upgrading a requested or submitted count.
  if (!confirmed_algorithm && cadence.game_algorithm_multiplier > 1
      && cadence.fg_algorithm && cadence.fg_algorithm_ns > 0
      && now >= cadence.fg_algorithm_ns
      && now - cadence.fg_algorithm_ns <= output_framerate::PresenterCadence::STALE_NS
      && measured.fresh && measured.attributed && !measured.ambiguous
      && measured.latest_complete_multiplier == cadence.game_algorithm_multiplier) {
    confirmed_algorithm = cadence.fg_algorithm;
    // The actual model receiver was the game's physical Streamline owner;
    // a matching display group is useful even if the SDK counter was absent.
    if (streamline && !streamline->disabled) {
      confirmed_streamline_pacing = true;
    }
  }
  // Passive game FG remains visible with Nexus FG disabled. Neither a menu
  // selection nor a matching frame count alone gives the model's identity.
  const auto original = output_rate.native_original_multiplier;
  if (!confirmed_algorithm && !output_rates.independent_attached && !output_rate.fg_off && original > 1
      && (output_rate.sdk_group_multiplier == original
          || (measured.fresh && measured.attributed && !measured.ambiguous
              && measured.latest_complete_multiplier == original))) {
    confirmed_algorithm = ui::Tr("Native DLSS-G");
    confirmed_streamline_pacing = output_rate.native_original_streamline;
  }
  const auto original_fsr = output_rate.native_fsr_multiplier;
  // Some native FSR presenters publish no distinguishable base/generated roles.
  // A healthy submitted Generate receipt can still identify the active producer
  // on this live output; the measured group remains the only multiplier source.
  // A displayed count might still describe a preceding algorithm at the
  // same multiplier. Require this FSR producer's own successful forward.
  if (!confirmed_algorithm && !output_rates.independent_attached && original_fsr > 1
      && output_rate.native_fsr_submitted && measured.fresh && measured.attributed && !measured.ambiguous
      && (measured.latest_complete_multiplier == original_fsr
          || (!measured.latest_complete_multiplier && measured.fps))) {
    confirmed_algorithm = ui::Tr(output_rate.native_fsr30 ? "Native FSR 3.0" : "Native FSR 3.1");
    fsr_pacing = true;
  }
  output_rates.pcl_requested = external.requested && !carrier.output_pid;
  if (output_rates.pcl_requested && measured.fresh && measured.attributed) output_rates.pcl_ms = measured.pcl_ms;
  if (measured.state == presentmon::SourceState::DENIED || measured.state == presentmon::SourceState::FAILED) {
    output_rates.collector_error = measured.status_code;
    output_rates.collector_failed = true;
  }
  const bool measured_display = cadence.ApplyDisplayMeasurement(measured);
  if (measured_display) {
    output_rates.displayed = *measured.fps;
    // The accepted-submission publication has its own clock and locks. Do
    // not enter that fallback while current display evidence covers this HUD.
    cadence.headline_rate.reset();
  } else if (carrier.output_pid) {
    // The carrier can repaint its menu without receiving a single game frame.
    // Neither its Present callbacks nor SDK submission counts are game FPS.
    output_rates.displayed = 0.;
    cadence.headline_rate.reset();
    cadence.formatted_display_rate.reset();
    cadence.text.clear();
    cadence.fps_label = "Displayed output FPS";
    cadence.fps_tip = "No current completed sample";
  } else {
    if (read_accepted_dxgi) {
      std::shared_ptr<temporal_backend::client::Module> module;
      {
        std::shared_lock lock(temporal_backend::client::modules.mutex);
        module = temporal_backend::client::modules.current;
      }
      double rate = 0.;
      if (module != nullptr && module->accepted_output_dxgi != nullptr
          && module->accepted_output_dxgi(reinterpret_cast<IDXGISwapChain4*>(cadence.independent_frontend),
              nullptr, headline_generation, false, &rate)) {
        output_rates.accepted_output_fps = rate;
      }
    }
    cadence.FormatHeadlineRate(output_rate, cached.frame, output_rates.accepted_output_fps,
        output_rates.accepted_output_owner, headline_output, headline_generation, now);
    if (sdk_headline && output_rates.accepted_output_owner) {
      cadence.fps_tip = output_framerate::SourceText(output_framerate::Source::INDEPENDENT_STREAMLINE);
    }
  }
  const auto displayed_multiplier = measured.fresh && measured.attributed ? measured.latest_complete_multiplier : std::nullopt;
  const bool displayed_group_changed = displayed_multiplier != cached.displayed_multiplier;
  cached.displayed_multiplier = displayed_multiplier;
  if (monitor_history.active && monitor_requested.load()) {
    const bool valid = measured.fresh && measured.attributed && measured.latest_interval_ms && measured.fps;
    if (cadence.recorded_chain != (valid ? measured.chain : 0) || (valid && cadence.recorded_hardware != measured.hardware_only)) {
      monitor_history.values.BeginSegment();
      cadence.recorded_chain = valid ? measured.chain : 0;
      cadence.recorded_interval = 0;
    }
    if (valid && cadence.recorded_interval != measured.interval_end_qpc) {
      cadence.recorded_interval = measured.interval_end_qpc;
      cadence.recorded_hardware = measured.hardware_only;
      const auto record_optional = [&](ui::MonitorMetric metric, const std::optional<double>& reading) {
        if (ui_runtime_monitor_state.trend_mask & (1u << static_cast<unsigned>(metric))) {
          monitor_history.values.Add(metric, now, static_cast<float>(reading.value_or(0.)), reading.has_value(), false, true);
        } else {
          auto& series = monitor_history.values.series[static_cast<size_t>(metric)];
          if (series.count && series.At(series.count - 1).valid) monitor_history.values.Add(metric, now, 0.f, false);
        }
      };
      record_optional(ui::MonitorMetric::LOW_1PCT, measured.one_percent_low);
      record_optional(ui::MonitorMetric::PCL, measured.pcl_ms);
      monitor_history.values.Add(ui::MonitorMetric::INTERVAL, now, static_cast<float>(*measured.latest_interval_ms));
      monitor_history.values.Add(ui::MonitorMetric::FPS, now, static_cast<float>(*measured.fps), true, false, true);
    }
  } else {
    cadence.recorded_chain = cadence.recorded_interval = 0;
  }
  const auto& previous_rates = cached.monitor.output_rates;
  const bool group_changed = cached.streamline != streamline;
  const bool display_measurement_changed = cached.streamline.has_value() != streamline.has_value()
      || previous_rates.accepted_output_fps.has_value() != output_rates.accepted_output_fps.has_value()
      || previous_rates.accepted_output_owner != output_rates.accepted_output_owner
      || previous_rates.independent_attached != output_rates.independent_attached
      || previous_rates.vfg_applied_multiplier != output_rates.vfg_applied_multiplier
      || previous_rates.xefg_applied_multiplier != output_rates.xefg_applied_multiplier
      || previous_rates.xefg_base_only != output_rates.xefg_base_only
      || (previous_rates.accepted_multiplier > 0.) != (output_rates.accepted_multiplier > 0.);
  const auto update_display_fields = [&](ui::StatusSummaryFields& fields) {
    fields.source_pid = carrier.source_pid;
    fields.output_pid = carrier.output_pid;
    const bool current = measured.fresh && measured.attributed && !measured.ambiguous;
    fields.hardware = {};
    if (current && measured.hardware_displays) {
      fields.hardware = {measured.hardware_fps, measured.hardware_base, measured.hardware_generated,
                         measured.hardware_repeated, measured.hardware_unknown};
    }
    const auto number = [&](size_t index, const std::optional<double>& reading) -> const std::string& {
      const auto value = current ? reading : std::nullopt;
      if (value != cadence.metric_values[index]) {
        cadence.metric_values[index] = value;
        char text[32]{};
        if (value) std::snprintf(text, sizeof(text), index >= 2 ? "%.1fms" : "%.0f", *value);
        cadence.metric_text[index] = text;
      }
      return cadence.metric_text[index];
    };
    fields.low = number(0, measured.one_percent_low);
    fields.base = number(1, measured.displayed_base_fps);
    fields.p95 = number(2, measured.interval_p95_ms);
    fields.pcl = number(3, measured.pcl_ms);
    fields.algorithm = confirmed_algorithm ? confirmed_algorithm : "";
    fields.pacing = (pacing_owner && *pacing_owner != temporal_backend::PacingOwner::UNCONFIRMED
        ? ui::Tr(ui::XeFGPacingOwnerLabel(*pacing_owner))
        : confirmed_streamline_pacing ? "Streamline" : native_xefg_pacing ? ui::Tr("Intel SDK") : fsr_pacing ? "AMD FSR" : "");
  };
  const auto refresh_cadence = [&] {
    update_display_fields(cached.summary);
    cached.monitor.summary.source_pid = cached.summary.source_pid;
    cached.monitor.summary.output_pid = cached.summary.output_pid;
    cached.monitor.summary.hardware = cached.summary.hardware;
    cached.monitor.summary.low = cached.summary.low;
    cached.monitor.summary.base = cached.summary.base;
    cached.monitor.summary.p95 = cached.summary.p95;
    cached.monitor.summary.pcl = cached.summary.pcl;
    cached.monitor.summary.pacing = cached.summary.pacing;
    cached.monitor.summary.algorithm = cached.summary.algorithm;
    cached.summary.fps = cached.monitor.summary.fps = monitor_cadence.text;
    cached.summary.fps_label = cached.monitor.summary.fps_label = monitor_cadence.fps_label;
    cached.summary.fps_tip = cached.monitor.summary.fps_tip = monitor_cadence.fps_tip;
    cached.card.frame_ms = cached.monitor.card.frame_ms = (frame_current ? frame.interval_ms : 0.f);
    if (group_changed && cached.card.present_before_fg && cached.card.frame_gen_multiplier != output_rate.sdk_group_multiplier) {
      // A cached delivery must not advertise the previous group's count
      // while a fresh card is awaiting its own matching frame identity.
      cached.card.frame_gen_multiplier = cached.monitor.card.frame_gen_multiplier = 0;
    }
    cached.monitor.output_rates = output_rates;
    if (need_monitor && MonitorInstrumentDemand()) {
      cached.monitor.instruments.CopyDisplayFrom(cadence.instrument_receipt);
    }
    cached.streamline = streamline;
    cached.monitor.fg_pacing_owner = pacing_owner;
  };
  // Use the same selected-output observations as the numeric heading.
  // A valid dynamic base-only group is not a failure or a synthetic active group.
  const auto fg_feature = [&](const std::optional<temporal_backend::WindowResult>& independent_fg) {
    using State = ui::MonitorFeatureState;
    using Result = temporal_backend::WindowResult;
    if (displayed_multiplier && *displayed_multiplier > 1u) return State::ACTIVE;
    if (carrier.output_pid) return State::PENDING;
    const bool independent = output_rates.independent_attached;
    const bool native_off = !independent && (output_rate.fg_off || output_rate.native_mode == 0u);
    if (native_off || independent_fg == Result::DISABLED || (streamline && streamline->disabled)) {
      return State::OFF;
    }
    if ((displayed_multiplier && *displayed_multiplier == 1u) || output_rates.xefg_base_only
        || (streamline && streamline->delivered == 1u) || independent_fg == Result::MEDIA_BASE_ONLY) {
      return State::PENDING;
    }
    if (output_rates.vfg_applied_multiplier.value_or(0u) > 1u
        || output_rates.xefg_applied_multiplier.value_or(0u) > 1u
        || (streamline && streamline->delivered > 1u
            && (!streamline->submitted || streamline->submitted == streamline->delivered))
        || (independent ? output_rates.accepted_multiplier : output_rate.observed_multiplier) > 1.) {
      return State::ACTIVE;
    }
    if (independent_fg == Result::FAILED) return State::FAILED;
    if (independent_fg == Result::INVALID_INPUT || independent_fg == Result::HDR_FORMAT_UNSUPPORTED
        || independent_fg == Result::HOST_GUI_FAILED) return State::WARNING;
    return confirmed_algorithm ? State::ACTIVE : State::PENDING;
  };
  const auto summarize_fg = [&](ui::StatusSummaryFields* summary,
                                const std::optional<temporal_backend::WindowResult>& independent_fg) {
    summary->fg = "—";
    const auto append_submitted_multiplier = [&] {
      if (streamline && streamline->submitted) {
        summary->fg_tip += std::string("\n") + ui::Tr("Submitted FG multiplier") + ": "
            + std::to_string(streamline->submitted) + "x";
      }
    };
    if (displayed_multiplier) {
      summary->fg = std::to_string(*displayed_multiplier) + "x";
      summary->fg_tip = "PresentMon";
      if (!carrier.output_pid) append_submitted_multiplier();
      return;
    }
    if (carrier.output_pid) {
      summary->fg_tip = ui::Tr("FG output rate is unknown");
      return;
    }
    char multiplier[96]{};
    char multiplier_detail[96]{};
    const bool independent = output_rates.independent_attached;
    const bool native_off = !independent && (output_rate.fg_off || output_rate.native_mode == 0u);
    const double observed_multiplier = (independent ? output_rates.accepted_multiplier : output_rate.observed_multiplier);
    if (native_off || (independent && independent_fg == temporal_backend::WindowResult::DISABLED)) {
      summary->fg = ui::Tr("Not enabled");
    } else if (streamline) {
      summary->fg_tip = ui::Tr("FG multiplier");
      if (streamline->disabled) {
        summary->fg = ui::Tr("Not enabled");
      } else {
        if (streamline->delivered && (!streamline->submitted || streamline->submitted == streamline->delivered)) {
          std::snprintf(multiplier, sizeof(multiplier), "%ux", streamline->delivered);
          summary->fg = multiplier;
          if (streamline->delivered == 1) summary->fg_tip += std::string("\n") + ui::Tr("Base frames only");
        } else {
          // The driver's asynchronous submission group is not a displayed
          // group. It can disagree with the SDK's latest presented count.
          summary->fg = ui::Tr(streamline->dynamic ? "Dynamic" : "Pending confirmation");
          summary->fg_tip += std::string("\n") + ui::Tr("FG output rate is unknown");
        }
        if (streamline->delivered) {
          summary->fg_tip += std::string("\n") + ui::Tr(confirmed_streamline_pacing ? "Streamline multiplier" : "FG multiplier")
              + ": " + std::to_string(streamline->delivered) + "x";
        }
        append_submitted_multiplier();
      }
      return;
    } else if (output_rates.vfg_applied_multiplier || output_rates.xefg_applied_multiplier) {
      const auto applied = output_rates.vfg_applied_multiplier.value_or(output_rates.xefg_applied_multiplier.value_or(0u));
      std::snprintf(multiplier, sizeof(multiplier), "%ux", applied);
    } else if (observed_multiplier > 0.) {
      std::snprintf(multiplier_detail, sizeof(multiplier_detail), ui::Tr("Observed ~%.1fx"), observed_multiplier);
    } else if (output_rate.dynamic && !independent) {
      summary->fg = ui::Tr("Dynamic");
    } else if (!independent && output_rate.declared_multiplier > 1) {
      std::snprintf(multiplier_detail, sizeof(multiplier_detail), ui::Tr("Declared %ux"), output_rate.declared_multiplier);
    } else if (!independent && output_rate.requested_multiplier > 1) {
      std::snprintf(multiplier_detail, sizeof(multiplier_detail), ui::Tr("Requested %ux"), output_rate.requested_multiplier);
    }
    if (multiplier[0] != 0) summary->fg = multiplier;
    summary->fg_tip = ui::Tr(independent ? "Submitted FPS" : output_framerate::SourceText(output_rate.source));
    if (output_rates.vfg_applied_multiplier || output_rates.xefg_applied_multiplier) {
      summary->fg_tip = std::string(ui::Tr("FG multiplier"))
          + "\n" + ui::Tr(measured_display ? cadence.fps_label : "Physically accepted FPS") + ": "
          + (cadence.text.empty() ? ui::Tr("Pending confirmation") : cadence.text);
    }
    if (output_rates.xefg_base_only && independent_fg != temporal_backend::WindowResult::DISABLED) {
      summary->fg = ui::Tr("Base frames only");
    } else if (independent && multiplier[0] == 0) {
      if (independent_fg != temporal_backend::WindowResult::DISABLED) {
        summary->fg = ui::Tr("Pending confirmation");
      }
      summary->fg_tip = ui::Tr(independent_fg && *independent_fg != temporal_backend::WindowResult::READY
          ? IndependentFgStatusText(*independent_fg) : "FG output rate is unknown");
    } else if (!independent && fg_requested && !native_off && !output_rate.dynamic && multiplier[0] == 0 && multiplier_detail[0] == 0) {
      summary->fg = ui::Tr("Pending confirmation");
      summary->fg_tip = std::string(ui::Tr("Frame generation")) + "\n" + ui::Tr("FG output rate is unknown");
    }
    if (multiplier_detail[0] != 0) summary->fg_tip += std::string("\n") + multiplier_detail;
  };
  refresh_cadence();
  const auto key = MonitorSnapshotKey(output);
  const auto xefg = (observed_xefg != nullptr ? *observed_xefg : ReadSelectedXefgStatus());
  // Entering a proven next frame does not invalidate the already checked
  // delivery. A new epoch, an actual refusal, or losing continuity still does.
  auto card_status = xefg;
  if (card_status && card_status->continuing_submission) {
    card_status->recording = false;
  }
  const bool changed = key != cached.key || cached.output != output || cached.adaptive_sources != adaptive_sources
      || cached.xefg_status != card_status;
  const bool edit_reuse_changed = need_monitor && cached.edit_reuse_revision
      != present_edit_reuse_monitor_revision.load(std::memory_order_acquire);
  if (!changed && !display_measurement_changed && !edit_reuse_changed && (!need_monitor || (cached.complete && (!include_chain || cached.chain_available)))
      && now <= cached.valid_until_ns && now >= cached.attempted_ns
      && now - cached.attempted_ns < kMonitorRefreshNs) {
    if (group_changed || displayed_group_changed) {
      summarize_fg(&cached.summary, std::nullopt);
      cached.monitor.summary.fg = cached.summary.fg;
      cached.monitor.summary.fg_tip = cached.summary.fg_tip;
      cached.monitor.fg_state = fg_feature(std::nullopt);
      cached.monitor.instruments.fg_off = cached.monitor.fg_state == ui::MonitorFeatureState::OFF;
    }
    return cached;
  }
  if (changed || now > cached.valid_until_ns
      || (cached.sampled_ns != 0 && now - cached.sampled_ns > ui::RecentHealthWindow::kStaleNs)) {
    InvalidateMonitorDisplay(xefg);
    if (cached.output != output) {
      monitor_history.latest = {};
      monitor_history.contracts = {};
      monitor_history.summed = {};
      monitor_history.reset_cursor = true;
      monitor_history.values.ClearCadence();
      monitor_history.values.ClearGpu();
    }
    refresh_cadence();
  }
  cached.key = key;
  cached.output = output;
  cached.xefg_status = card_status;
  cached.adaptive_sources = adaptive_sources;
  cached.attempted_ns = now;
#if defined(IMGUI_ENABLE_TEST_ENGINE)
  if (monitor_snapshot_before_lock != nullptr) {
    monitor_snapshot_before_lock();
  }
#endif
  RuntimeTryLock lock(runtime_mutex);
  if (!lock.owns_lock()) {
    if (streamline || !output_rates.independent_attached || cadence.independent_vfg) {
      // Scoped SDK status or the sampled VFG receipt is available without this lock.
      summarize_fg(&cached.summary, std::nullopt);
      cached.monitor.summary.fg = cached.summary.fg;
      cached.monitor.summary.fg_tip = cached.summary.fg_tip;
      cached.monitor.fg_state = fg_feature(std::nullopt);
      cached.monitor.instruments.fg_off = cached.monitor.fg_state == ui::MonitorFeatureState::OFF;
    }
    if (edit_reuse_changed) {
      cached.monitor.current_conclusion.clear();
      cached.monitor.edit_reuse_effective.clear();
      cached.monitor.edit_reuse_reason.clear();
    }
    ++cached.deferred;
    return cached;
  }
  if (need_monitor) {
    cached.edit_reuse_revision = present_edit_reuse_monitor_revision.load(std::memory_order_relaxed);
  }
  now = SteadyNowNs();
  cached.attempted_ns = now;
  if (monitor_history.reset_cursor) {
    monitor_history.consumed = gpu_timers::monitor_events.published;
    monitor_history.reset_cursor = false;
  }
  const auto session_inputs = CollectCardInputs(ComputeNrVerdict(CollectFunnelInputs(xefg)), now, xefg);
  const auto health_mask = health_active_mask.load();
  auto plan = RequestedStagePlan();
  auto timings = std::array{gpu_timers::stage_stats[0], gpu_timers::stage_stats[1], gpu_timers::stage_stats[2]};
  auto proofs = std::array{gpu_timers::execution_stats[0], gpu_timers::execution_stats[1], gpu_timers::execution_stats[2]};
  std::array<gpu_timers::Stats, 3> completions;
  {
    std::shared_lock observation_lock(card_observation.mutex);
    completions = card_observation.completions;
  }
  gpu_comparison::Identity current_identity;
  if (gpu_timers::comparison_settings != nullptr) gpu_timers::comparison_settings(&current_identity);
  // Lite may run at either stage. Only a completion scoped to the selected
  // output and current settings can move the monitor to the fallback stage.
  const bool lite = LiteAutomatic();
  const auto candidate = lite ? stage_plan::LitePresent(plan) : plan;
  const auto latest = [&](stage_plan::Stage stage) {
    const auto group = (stage == stage_plan::Stage::PRESENT ? candidate : plan).At(stage);
    const auto index = static_cast<size_t>(stage);
    uint64_t sequence = 0;
    for (const auto* sample : {&proofs[index], &timings[index], &completions[index]}) {
      if (CurrentSelectedMonitorSample(*sample, group, output, now, current_identity)) {
        sequence = std::max(sequence, sample->sequence);
      }
    }
    return sequence;
  };
  if (lite && stage_plan::UsesLitePresent(candidate) && !stage_plan::UsesLitePresent(plan)
      && latest(stage_plan::Stage::PRESENT) > latest(stage_plan::Stage::RENDER)) plan = candidate;
  const bool vulkan_nr_owner = (need_monitor && owner != nullptr && cadence.owner == owner
      && cadence.epoch == epoch && stage_source_api.load() == capability::Api::VULKAN
      && owner->get_device() == vk::game_api_device.load());
  std::optional<stage_plan::Stage> vulkan_sample_stage;
  if (vulkan_nr_owner) {
    vk::spatial_monitor.Poll(now);
    const auto& sample = vk::spatial_monitor.completed;
    const auto& identity = sample.identity;
    const auto& facts = vk::configuration_facts;
    const auto stage = facts.group.stage;
    const auto group = (lite && stage == stage_plan::Stage::PRESENT ? candidate : plan).At(stage);
    const bool current = FreshGpuSample(sample, now) && group.count == 1 && group.begin == sample.passes[0].id
        && facts.recorded_passes == 1
        && identity.source_generation == facts.source_generation && facts.source_generation != 0
        && identity.configuration_generation == current_identity.configuration_generation
        && identity.device_session == gpu_timers::device_session && identity.config_epoch == current_identity.config_epoch
        && identity.settings_hash == current_identity.settings_hash && identity.resolution_hash == current_identity.resolution_hash
        && identity.route == current_identity.route && identity.fg == current_identity.fg;
    if (current) {
      if (lite && stage == stage_plan::Stage::PRESENT) plan = candidate;
      vulkan_sample_stage = stage;
      const auto index = static_cast<size_t>(stage);
      proofs[index] = sample;
      if (sample.total_us != 0) timings[index] = sample;
    }
  }
  std::array<bool, 3> timing_current{}, proof_current{}, completion_fallback{};
  bool video_completion = false;
  std::array<const gpu_timers::Stats*, 3> adaptive_completions{};
  for (size_t stage = 0; stage < timings.size(); ++stage) {
    const auto group = plan.At(static_cast<stage_plan::Stage>(stage));
    timing_current[stage] = CurrentSelectedMonitorSample(timings[stage], group, output, now, current_identity);
    proof_current[stage] = CurrentSelectedMonitorSample(proofs[stage], group, output, now, current_identity);
    if (!proof_current[stage] && group.stage == stage_plan::Stage::PRESENT) {
      video_completion = ReadVideoCompletion(group, output, now, current_identity, &proofs[stage]);
      proof_current[stage] = video_completion;
    }
    if (vulkan_sample_stage == group.stage) {
      // Vulkan has a proved NR device/stage, not a DXGI output generation.
      proof_current[stage] = true;
      timing_current[stage] = proofs[stage].total_us != 0;
    }
    // A newer completion can prove a different working contract while an
    // older timed recording is still fresh. Do not attach its cost to that size.
    if (timing_current[stage] && proof_current[stage] && proofs[stage].sequence > timings[stage].sequence) {
      for (size_t pass = 0; pass < timings[stage].passes.size(); ++pass) {
        const auto& timed = timings[stage].passes[pass];
        const auto& completed = proofs[stage].passes[pass];
        timing_current[stage] &= timed.id == completed.id && timed.model == completed.model
            && timed.width == completed.width && timed.height == completed.height
            && timed.output_width == completed.output_width && timed.output_height == completed.output_height
            && timed.state == completed.state && timed.look_measured == completed.look_measured
            && timed.spatial == completed.spatial;
      }
    }
    completion_fallback[stage] = !timing_current[stage] && !proof_current[stage]
        && CurrentSelectedMonitorSample(completions[stage], group, output, now, current_identity);
    if (!adaptive_sizing || !output || group.count == 0) continue;
    // The publisher can change while the monitor waits for the runtime lock.
    cached.adaptive_sources[stage] = CopyAdaptiveStatus(output, group.stage, now).display_source_generation;
    const AdaptiveCompletionKey scope_key{output.generation, cached.adaptive_sources[stage]};
    const auto& scopes = adaptive_completion_scopes[stage];
    if (const auto it = scopes.find(scope_key); it != scopes.end()
        && CurrentCompletedGroup(it->second.retained, group, now, nullptr, &scope_key)) {
      adaptive_completions[stage] = &it->second.retained;
    }
  }
  std::array<PassResolutionSettings, kMaxNrPasses> resolutions;
  std::array<uint32_t, kMaxNrPasses> models{};
  std::array<uint32_t, kMaxNrPasses> resolved_models{};
  for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
    resolutions[pass] = CurrentPassResolution(pass);
    models[pass] = pass == 0 || pass_preset[pass - 1].load() == 0 ? preset.load() : pass_preset[pass - 1].load();
    resolved_models[pass] = nr_model::ResolvePreset(models[pass], 0, direct_runtime_requirements.dual_models);
  }
  if (monitor_history.active && monitor_requested.load()) {
    auto& history = monitor_history;
    auto& events = gpu_timers::monitor_events;
    if (history.needs_baseline || history.session != gpu_timers::device_session) {
      if (history.session != UINT64_MAX && history.session != gpu_timers::device_session) {
        history.values.BeginSegment();
      }
      history.values.ClearGpu();
      history.latest = {};
      history.contracts = {};
      history.summed = {};
      history.consumed = events.published;
      history.session = gpu_timers::device_session;
      history.needs_baseline = false;
    }
    if (events.published < history.consumed || events.published - history.consumed > events.CAPACITY) {
      history.values.BeginSegment();
      history.values.ClearGpu();
      history.latest = {};
      history.contracts = {};
      history.summed = {};
      history.consumed = (events.published > events.CAPACITY ? events.published - events.CAPACITY : 0);
    }
    for (; history.consumed < events.published; ++history.consumed) {
      const auto& event = events.samples[history.consumed % events.CAPACITY];
      const size_t stage = gpu_timers::StageIndex(event.path);
      const auto group = plan.At(static_cast<stage_plan::Stage>(stage));
      if (group.count == 0) continue;
      const bool current = output && event.identity.display_output_generation == output.generation
            && CurrentGpuSample(event, now, &current_identity);
      const auto& previous = history.contracts[stage];
      bool same_contract = previous.sequence == 0 || (previous.identity == event.identity
          && previous.queue == event.queue && previous.width == event.width && previous.height == event.height);
      for (size_t pass = 0; pass < event.passes.size() && same_contract && previous.sequence != 0; ++pass) {
        const auto& a = previous.passes[pass];
        const auto& b = event.passes[pass];
        same_contract = a.id == b.id && a.model == b.model && a.width == b.width && a.height == b.height
            && a.output_width == b.output_width && a.output_height == b.output_height
            && a.look_measured == b.look_measured && a.spatial == b.spatial;
      }
      if (current && !same_contract) {
        history.values.BeginSegment();
        history.latest = {};
        history.contracts = {};
        history.summed = {};
      }
      // Rejected events invalidate the latest measurement and leave a gap;
      // their absent queue/dimensions cannot replace a known valid contract.
      if (current) history.contracts[stage] = event;
      history.latest[stage] = event;
      for (uint32_t local = 0; local < group.count; ++local) {
        const auto id = group.begin + local;
        const auto& pass = event.passes[local];
        history.values.Add(static_cast<ui::MonitorMetric>(static_cast<unsigned>(ui::MonitorMetric::PASS_1) + id),
            event.measured_ns, pass.total_us / 1000.f, current && pass.id == id
                && pass.model == resolved_models[id] && pass.state == gpu_timers::SampleState::VALID
                && pass.width != 0 && pass.height != 0 && pass.output_width != 0 && pass.output_height != 0);
      }
      std::array<bool, 3> raw_current{};
      bool all_new = true;
      for (uint32_t index = 0; index < plan.group_count; ++index) {
        const auto required = static_cast<size_t>(plan.groups[index].stage);
        raw_current[required] = output && history.latest[required].identity.display_output_generation == output.generation
            && CurrentGpuSample(history.latest[required], now, &current_identity);
        all_new &= history.latest[required].sequence > history.summed[required];
      }
      const auto raw_total = SummarizeMonitorGpu(plan, history.latest, raw_current, resolved_models);
      if (raw_total.valid && all_new) {
        history.values.Add(ui::MonitorMetric::GPU, event.measured_ns, raw_total.milliseconds, true, raw_total.reference);
        for (size_t index = 0; index < history.latest.size(); ++index) history.summed[index] = history.latest[index].sequence;
      } else if (!raw_total.valid) {
        history.values.Add(ui::MonitorMetric::GPU, event.measured_ns, 0.f, false);
      }
    }
    // Expiry marks a gap once. A UI cache read never appends a measurement.
    for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
      const auto stage = static_cast<size_t>(plan.effective[pass]);
      if (!CurrentGpuSample(history.latest[stage], now, &current_identity)) {
        history.values.Add(static_cast<ui::MonitorMetric>(static_cast<unsigned>(ui::MonitorMetric::PASS_1) + pass), now, 0.f, false);
        history.values.Add(ui::MonitorMetric::GPU, now, 0.f, false);
      }
    }
  }
  const auto current_execution = [&](size_t stage) -> const gpu_timers::Stats* {
    if (adaptive_sizing && adaptive_completions[stage] != nullptr) return adaptive_completions[stage];
    if (proof_current[stage] && (!timing_current[stage] || proofs[stage].sequence > timings[stage].sequence)) {
      return &proofs[stage];
    }
    if (timing_current[stage]) return &timings[stage];
    if (completion_fallback[stage]) return &completions[stage];
    return nullptr;
  };
  const auto& present_group = plan.At(stage_plan::Stage::PRESENT);
  const auto delivery = (plan.valid ? ReadSelectedMonitorDelivery(output, present_group, now) : MonitorDelivery{});
  const gpu_timers::Stats* first_execution = nullptr;
  bool all_groups_executed = plan.valid && plan.group_count != 0;
  for (uint32_t index = 0; index < plan.group_count; ++index) {
    const auto& group = plan.groups[index];
    const auto* found = current_execution(static_cast<size_t>(group.stage));
    if (index == 0) first_execution = found;
    all_groups_executed &= (found != nullptr);
  }
  const auto inputs = ProjectSelectedCardInputs(session_inputs, present_group.count != 0,
      (all_groups_executed || present_group.count != 0 ? first_execution : nullptr), delivery, output_rate, xefg);
  const auto& verdict = inputs.verdict;
  const auto independent_fg = (fg_requested ? ReadIndependentDxgiStatus(output, now) : std::nullopt);
  auto card = ui::ComputeStatusCard(inputs);
  if (!xefg && present_group.count != 0 && current_execution(static_cast<size_t>(stage_plan::Stage::PRESENT)) != nullptr
      && delivery.consumer == MonitorConsumer::NONE && inputs.verdict.state == NrState::kNotEngaged) {
    ui::card_internal::Set(card, ui::CardId::kStarting, ui::CardTone::kIdle, ui::CardGlyph::kWaiting,
        "GPU complete: single submission", "Pending confirmation");
  }
  lock.unlock();

  card.observed_fg_route = (inputs.present_before_fg ? ui::FgRoute::kBeforeFg : ui::FgRoute::kUnknown);
  ui_fg_route.route = card.observed_fg_route;
  card.fg_declared = output_framerate::IsCurrentOutput(output)
      && (fg::xefg::Enabled(output) || output_framerate::NativeMode(output).value_or(0) != 0);
  unsigned warnings = card.tone == ui::CardTone::kWarn || card.tone == ui::CardTone::kBad ? 1u : 0u;
  for (size_t issue = 0; issue < health::kRowCount; ++issue) {
    warnings += ((health_mask >> issue) & 1u) != 0 && health::kRows[issue].tone == health::Tone::kWarn;
  }
  warnings += streamline_hooks_enabled.load() && hooks_enabled.load();
  warnings += card.present_gaps != 0;
  std::string execution;
  for (size_t stage = 0; stage < timings.size(); ++stage) {
    if (current_execution(stage) == nullptr) continue;
    if (!execution.empty()) execution += " + ";
    execution += ui::StageDisplayName(static_cast<stage_plan::Stage>(stage));
  }
  if (execution.empty()) execution = ui::Tr("Execution stage pending confirmation");
  // Independent stage windows support a reference work sum, never a shared
  // execution-cycle latency. Keep that distinction out of the legacy FPS estimate.
  card.nr_gpu_ms = card.nr_present_ms = 0.f;
  card.frame_ms = (frame_current ? frame.interval_ms : 0.f);
  const auto gpu_total = SummarizeMonitorGpu(plan, timings, timing_current, resolved_models);
  if (gpu_total.valid && !gpu_total.reference) card.nr_gpu_ms = gpu_total.milliseconds;
  ui::StatusSummaryFields summary;
  summary.fps = monitor_cadence.text;
  summary.fps_label = monitor_cadence.fps_label;
  summary.fps_tip = monitor_cadence.fps_tip;
  summary.stage = execution;
  update_display_fields(summary);
  summarize_fg(&summary, independent_fg);
  summary.gpu_reference = gpu_total.reference;
  if (gpu_total.reference) {
    summary.gpu_tip = "Reference sum of recent stage GPU times, including each stage's shared work once. Not same-frame or FG end-to-end latency.";
  } else if (gpu_total.incompatible) {
    summary.gpu_tip = "Stage measurements use different queues or conditions. See per-pass GPU times.";
  } else if (gpu_total.missing_stages != 0) {
    summary.gpu_tip = "Some stages have no current GPU measurement. See per-pass GPU times.";
  }
  if (gpu_total.valid) {
    char cost[64];
    std::snprintf(cost, sizeof(cost), "%.1fms", gpu_total.milliseconds);
    summary.gpu = cost;
  }
  summary.resolution = ui::Tr("Pending confirmation");
  summary.resolution_tip = ui::Tr("No current completed sample");
  ui::MonitorInputs monitor{.card = card, .now_ns = now, .output_rates = output_rates, .fg_pacing_owner = pacing_owner};
  monitor.summary = summary;
  monitor.fg_state = fg_feature(independent_fg);
  if (need_monitor && MonitorInstrumentDemand()) {
    monitor.instruments.CopyDisplayFrom(cadence.instrument_receipt);
  }
  monitor.instruments.fg_off = monitor.fg_state == ui::MonitorFeatureState::OFF;
  if (gpu_total.valid) {
    monitor.instruments.Set(ui::instruments::Id::NR_GPU, gpu_total.milliseconds);
    monitor.instruments.nr_reference = gpu_total.reference;
  }
  if (!sr::enabled.load(std::memory_order_relaxed)) monitor.sr_state = ui::MonitorFeatureState::OFF;
  if (need_monitor && scene_output) {
    const auto scene = scene_feed::Read(scene_output);
    monitor.scene = SceneUsage(scene, now, &monitor.scene_summary);
    if (sr_requested && !bridge::IsCarrierProcess()) {
      const auto sr_output = DescribeSrOutput(scene, now, vulkan_dlaa ? nullptr : SrOutputStream(scene_output),
          vulkan_dlaa ? &*vulkan_dlaa : nullptr);
      monitor.super_resolution = sr_output.FormatLine();
      monitor.sr_state = sr_output.feature_state;
    }
  }
  if (sr_requested && bridge::IsCarrierProcess()) {
    const auto present = sr::video::SnapshotPresentSr();
    if (!video::CarrierSrRequested()) {
      monitor.super_resolution = ui::Tr("VSR uses this output.");
    } else if (const auto size = video::ConfirmedCarrierSize(present); size.Valid()) {
      monitor.super_resolution = SrOutputStatus{size.NativeSize() ? "Present DLAA" : "Present SR", nullptr, size}.FormatLine();
      monitor.sr_state = ui::MonitorFeatureState::ACTIVE;
    } else {
      monitor.super_resolution = ui::Tr(present.state == sr::video::State::FAILED ? "DLSS SR could not process this frame."
                                                                                : "Waiting for first valid frame");
      if (present.state == sr::video::State::FAILED) {
        monitor.sr_state = ui::MonitorFeatureState::FAILED;
      } else if (present.state == sr::video::State::UNAVAILABLE || present.state == sr::video::State::UNSUPPORTED) {
        monitor.sr_state = ui::MonitorFeatureState::WARNING;
      }
    }
  }
  if (need_monitor) {
    if (edit_reuse_enabled.load()) {
      MonitorEditReuseResult observed;
      auto* const runtime = monitor_runtime.load();
      if (enabled.load() && runtime != nullptr && plan.valid && plan.group_count == 1
          && (runtime->get_device()->get_api() == reshade::api::device_api::d3d12
              || runtime->get_device()->get_api() == reshade::api::device_api::d3d11)
          && runtime->get_back_buffer_count() != 0) {
        const auto stage = plan.groups[0].stage;
        auto* const api_device = runtime->get_device();
        const auto device = renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(api_device->get_native()));
        const auto geometry = api_device->get_resource_desc(runtime->get_back_buffer(0)).texture;
        std::vector<const void*> buffers;
        if (stage == stage_plan::Stage::PRESENT) {
          const auto count = runtime->get_back_buffer_count();
          buffers.reserve(count);
          for (uint32_t index = 0; index < count; ++index) {
            buffers.push_back(renodx::utils::directx::NativeIdentity(
                reinterpret_cast<IUnknown*>(runtime->get_back_buffer(index).handle)));
          }
        }
        const auto matches_runtime = [&](const EditReuseMonitorFrame& frame) {
          if (frame.stage != stage || frame.device != device || device == nullptr
              || frame.recorded_ns <= 0 || now < frame.recorded_ns
              || now - frame.recorded_ns > ui::RecentHealthWindow::kStaleNs
              || frame.output_width != geometry.width || frame.output_height != geometry.height) return false;
          if (stage != stage_plan::Stage::PRESENT) return true;
          return frame.surface != nullptr && std::ranges::find(buffers, frame.surface) != buffers.end();
        };
        if (stage == stage_plan::Stage::PRESENT && fg::xefg::OwnsStream()) {
          const fg_service::Stream* selected = nullptr;
          for (const auto& [key, stream] : fg_service::streams) {
            if (key.first || stream.result != fg::Result::SUBMITTED || !matches_runtime(stream.edit_reuse_monitor[0])) continue;
            if (selected != nullptr) {
              selected = nullptr;
              break;
            }
            selected = &stream;
          }
          if (selected != nullptr) observed = ReadDeliveredEditReuse(
              selected->edit_reuse_monitor, selected->epoch, selected->application_frame, stage, now);
        } else if (stage == stage_plan::Stage::PRESENT) {
          if (!native_fg_owns.load()) {
            observed = ReadMonitorPresentEditReuse(device, buffers, now, matches_runtime);
          }
        } else {
          const FeatureState* selected = nullptr;
          for (const auto& [handle, source] : features) {
            if (!EditReuseSourceConfirmed(handle, source) || !matches_runtime(source.edit_reuse_monitor[0])) continue;
            if (selected != nullptr) {
              selected = nullptr;
              break;
            }
            selected = &source;
          }
          if (selected != nullptr) {
            const auto latest = features.find(last_source_plan.source_handle);
            if (last_source_plan.source_released || latest == features.end() || &latest->second != selected
                || selected->source_generation != last_source_plan.source_generation
                || std::ranges::any_of(live_effect_runtimes, [&](auto* other) {
                     return other != runtime && other->get_device()->get_api() == api_device->get_api()
                         && device == renodx::utils::directx::NativeIdentity(
                             reinterpret_cast<IUnknown*>(other->get_device()->get_native()));
                   })) selected = nullptr;
          }
          if (selected != nullptr) observed = ReadDeliveredEditReuse(
              selected->edit_reuse_monitor, selected->source_generation, selected->sr_sequence, stage, now);
        }
      }
      if (observed.rejection != PresentEditReuseRejection::NONE) {
        monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorOriginal);
        monitor.edit_reuse_reason = ui::Tr((observed.rejection == PresentEditReuseRejection::HDR10_SOURCE_UNCONFIRMED
            ? ui::text::kEditReuseMonitorHdr10SourceUnconfirmed : "Could not verify the game frame for x2 edit reuse"));
        if (observed.rejection == PresentEditReuseRejection::HDR10_SOURCE_UNCONFIRMED
            && card.id == ui::CardId::kStreamlineSetting) {
          monitor.current_conclusion.swap(monitor.edit_reuse_reason);
        }
      } else {
        switch (observed.delivery) {
          case EditReuseDelivery::REUSED: monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorActive); break;
          case EditReuseDelivery::PER_FRAME: monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorPerFrame); break;
          case EditReuseDelivery::ORIGINAL: monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorOriginal); break;
          default: monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorWaiting); break;
        }
      }
      switch (observed.reason) {
        case EditReuseBlock::PASSES: monitor.edit_reuse_reason = ui::Tr("x2 is unavailable for this pass configuration."); break;
        case EditReuseBlock::MASK: monitor.edit_reuse_reason = ui::Tr("An external region mask is active."); break;
        case EditReuseBlock::ADAPTIVE: monitor.edit_reuse_reason = ui::Tr("Adaptive resolution owns the current frame."); break;
        case EditReuseBlock::ROUTE: monitor.edit_reuse_reason = ui::Tr("The current delivery path does not support x2."); break;
        case EditReuseBlock::INPUTS: monitor.edit_reuse_reason = ui::Tr("The current inputs are incompatible with x2."); break;
        case EditReuseBlock::GEOMETRY: monitor.edit_reuse_reason = ui::Tr("The current resolution or Look is incompatible with x2."); break;
        case EditReuseBlock::ORDER: monitor.edit_reuse_reason = ui::Tr("The previous frame is not ready for reuse."); break;
        case EditReuseBlock::HISTORY: monitor.edit_reuse_reason = ui::Tr("The edit history is not ready for reuse."); break;
        case EditReuseBlock::NR_FAILED: monitor.edit_reuse_reason = ui::Tr("Neural Rendering failed for this frame."); break;
        case EditReuseBlock::SELECT_ORIGINAL: monitor.edit_reuse_reason = ui::Tr("Could not combine the reused edit with the original pixels."); break;
        case EditReuseBlock::SR_FAILED: monitor.edit_reuse_reason = ui::Tr("The game's super resolution failed for this frame."); break;
        default: break;
      }
    }
    if (inputs.recent) {
      const auto& recent = *inputs.recent;
      monitor.recent = {.available = true, .ready = recent.ready, .partial = recent.partial,
          .eligible = recent.eligible, .injected = recent.injected, .gaps = recent.gaps, .last_sample_ns = recent.last_sample_ns};
    }
    monitor.pass_count = plan.pass_count;
    monitor.gpu_scope = ui::Tr(summary.gpu_tip);
    if (gpu_total.incompatible) monitor.gpu_notice = ui::Tr(summary.gpu_tip);
    if (gpu_total.missing_stages != 0) {
      monitor.gpu_notice = std::string(ui::Tr("GPU timing unavailable")) + ": ";
      bool first = true;
      for (size_t stage = 0; stage < timings.size(); ++stage) {
        if ((gpu_total.missing_stages & (1u << stage)) == 0) continue;
        if (!first) monitor.gpu_notice += ", ";
        monitor.gpu_notice += ui::StageDisplayName(static_cast<stage_plan::Stage>(stage));
        first = false;
      }
      monitor.gpu_scope += std::string("\n") + monitor.gpu_notice;
    }
    const auto queried = stage_plan::UsesLitePresent(plan)
        ? QueryConfigurationCapability(LitePresentSettings(presets::Json::object())) : QueryConfigurationCapability();
    monitor.current_limit = queried.CanSubmit() ? ""
        : ui::Tr(queried.configuration.reason == capability::Reason::PLAN_REJECTED
            ? stage_plan::ReasonText(queried.plan_reason) : capability::ReasonText(queried.configuration.reason));
    if (inputs.gap_reason != nullptr) monitor.current_limit += std::string("\n") + ui::Tr(inputs.gap_reason);
    for (size_t issue = 0; issue < health::kRowCount; ++issue) {
      if (((health_mask >> issue) & 1u) != 0 && health::Counted(health::kRows[issue])) {
        monitor.current_limit += std::string("\n") + ui::Tr(health::kRows[issue].title);
        break;
      }
    }
    // Pass rows are presentation text. The minimal HUD keeps the shared
    // measurement and status evidence without constructing the execution chain.
    for (uint32_t pass = 0; include_chain && pass < plan.pass_count; ++pass) {
      auto& row = monitor.passes[pass];
      const auto stage = static_cast<size_t>(plan.effective[pass]);
      row.requested_stage = ui::StageDisplayName(plan.requested[pass]);
      row.effective_stage = plan.valid ? ui::StageDisplayName(plan.effective[pass]) : ui::Tr("Blocked");
      if (!plan.valid || plan.requested[pass] != plan.effective[pass]) {
        row.stage_reason = ui::Tr(stage_plan::ReasonText(plan.reason));
      }
      row.requested_model = nr_model::PresetName(models[pass]);
      const auto resolution = resolutions[pass];
      row.requested_size = resolution.follow_input ? ui::Tr("Follow input")
          : std::to_string(static_cast<int>(std::lround(resolution.scale * 100.f))) + "%";
      if (adaptive_sizing) {
        row.saved_manual_limit = row.requested_size;
        row.requested_size = ui::Tr("Pending confirmation");
      }
      const bool show_spatial = pass == 0 && nr_foveated_enabled.load(std::memory_order_relaxed);
      if (show_spatial) {
        row.spatial_layout = ui::Tr("Pending confirmation");
      }
      row.execution_proof = row.actual_model_proof = ui::Tr("Pending confirmation");
      row.actual_size = ui::Tr("No current completed sample");
      const auto& timing = timings[stage];
      const auto& proof = proofs[stage];
      const auto* completed = timing_current[stage] ? &timing : proof_current[stage] ? &proof : nullptr;
      if (proof_current[stage] && (completed == nullptr || proof.sequence > completed->sequence)) completed = &proof;
      if (completed == nullptr && completion_fallback[stage]) {
        completed = &completions[stage];
      }
      // A split recording proves the two work grids together. A single
      // adaptive stage sample cannot replace it or attest a common cap.
      const bool split_video = video_completion && plan.effective[pass] == stage_plan::Stage::PRESENT;
      if (adaptive_sizing && !split_video && vulkan_sample_stage != plan.effective[pass]) {
        completed = adaptive_completions[stage];
      }
      const gpu_timers::PassStats* observed_pass = nullptr;
      if (completed != nullptr) {
        for (const auto& sample : completed->passes) {
          if (sample.id != pass || sample.state != gpu_timers::SampleState::VALID
              || sample.width == 0 || sample.height == 0) continue;
          observed_pass = &sample;
          row.created_model_request = nr_model::PresetName(sample.model);
          row.model_adjustment_reason = ui::Tr(ModelRequestAdjustmentReason(models[pass], sample.model));
          row.execution_proof = ui::Tr("GPU complete: single submission");
          row.execution_confirmed = true;
          if (plan.effective[pass] == stage_plan::Stage::PRESENT && delivery.consumer == MonitorConsumer::NONE) {
            row.execution_proof += std::string("; ") + ui::Tr("Final presentation") + ": " + ui::Tr("Pending confirmation");
          }
          row.actual_size = std::to_string(sample.width) + " x " + std::to_string(sample.height);
          if (completed->width != 0 && completed->height != 0) {
            row.actual_scale = static_cast<float>(sample.width) / completed->width;
            char ratio[32];
            std::snprintf(ratio, sizeof(ratio), "%.0f%%", row.actual_scale * 100.f);
            row.actual_size += std::string(" (") + ratio + ")";
            if (pass == 0) {
              summary.resolution_ratio = ratio;
              const char* reference = ui::text::kResolutionReferenceUpscaled;
              switch (plan.effective[pass]) {
                case stage_plan::Stage::RENDER: reference = ui::text::kResolutionReferenceRender; break;
                case stage_plan::Stage::UPSCALED: break;
                case stage_plan::Stage::PRESENT: reference = ui::text::kResolutionReferencePresent; break;
              }
              summary.resolution_tip = std::string(ui::Tr("Pass")) + " 1\n"
                  + ui::Tr("Actual working resolution") + ": " + row.actual_size + "\n"
                  + ui::Tr(reference) + ": " + std::to_string(completed->width) + " x "
                  + std::to_string(completed->height);
            }
            if (adaptive_sizing && !split_video) {
              // The adaptive controller owns the uniform cap; NR consumes the
              // compact grid. These are distinct measurements of this receipt.
              if (sample.spatial.global_width != 0) {
                std::snprintf(ratio, sizeof(ratio), "%.0f%%",
                             100.f * static_cast<float>(sample.spatial.global_width) / completed->width);
              }
              row.requested_size = ratio;
            }
          }
          if (show_spatial && sample.spatial.layout != gpu_timers::SpatialLayout::NOT_REQUESTED) {
            using gpu_timers::SpatialLayout;
            const auto layout = sample.spatial.layout;
            row.spatial_layout = ui::Tr(layout == SpatialLayout::CENTER ? "Center-prioritized layout" : "Regular layout");
            switch (layout) {
              case SpatialLayout::PATH: row.spatial_reason = ui::Tr("The current NR path or settings require the regular layout."); break;
              case SpatialLayout::GUIDES: row.spatial_reason = ui::Tr("This frame lacks usable motion, depth or sampling position."); break;
              case SpatialLayout::RESOURCE:
              case SpatialLayout::RETRY: row.spatial_reason = ui::Tr("The compact NR model is temporarily unavailable."); break;
              case SpatialLayout::SIZE: row.spatial_reason = ui::Tr("The working size does not shrink with this layout."); break;
              default: break;
            }
          }
          if (pass == 0) {
            summary.resolution = row.actual_size;
          }
        }
      }
      if (timing_current[stage]) {
        for (const auto& sample : timing.passes) {
          if (sample.id != pass || sample.state != gpu_timers::SampleState::VALID
              || sample.model != resolved_models[pass] || sample.width == 0 || sample.height == 0
              || sample.output_width == 0 || sample.output_height == 0) continue;
          char cost[64];
          std::snprintf(cost, sizeof(cost), "%.3f ms", sample.total_us / 1000.f);
          if (show_spatial && observed_pass != nullptr
              && observed_pass->spatial.layout != gpu_timers::SpatialLayout::NOT_REQUESTED
              && observed_pass->spatial == sample.spatial
              && observed_pass->width == sample.width && observed_pass->height == sample.height) {
            char stage_cost[32];
            std::snprintf(stage_cost, sizeof(stage_cost), "%.3f ms", timing.total_us / 1000.f);
            row.spatial_layout += std::string("  |  ") + stage_cost;
            if (!row.spatial_reason.empty()) {
              row.spatial_reason += '\n';
            }
            row.spatial_reason += std::string(ui::Tr("Complete NR stage GPU time")) + ": " + stage_cost;
            if (vulkan_sample_stage == plan.effective[pass]) {
              char model_cost[32];
              std::snprintf(model_cost, sizeof(model_cost), "%.3f ms", sample.eval_us / 1000.f);
              row.spatial_reason += std::string("\n") + ui::Tr("NR GPU") + ": " + model_cost;
            }
          }
          row.gpu_cost = cost;
          row.gpu_state = ui::MonitorGpuState::CURRENT;
          monitor.instruments.Set(static_cast<ui::instruments::Id>(static_cast<unsigned>(ui::instruments::Id::PASS1) + pass),
              sample.total_us/1000.);
        }
      }
    }
  }
  cached.verdict = verdict;
  cached.inputs = inputs;
  cached.card = card;
  cached.summary = summary;
  monitor.summary = summary;
  cached.monitor = std::move(monitor);
  cached.execution = std::move(execution);
  cached.warnings = warnings;
  cached.sampled_ns = now;
  cached.valid_until_ns = now + ui::RecentHealthWindow::kStaleNs;
  for (size_t stage = 0; stage < timings.size(); ++stage) {
    if (timing_current[stage]) cached.valid_until_ns = (std::min)(cached.valid_until_ns,
        timings[stage].recorded_ns + gpu_timers::internal::kSampleAgeNs);
    if (proof_current[stage]) cached.valid_until_ns = (std::min)(cached.valid_until_ns,
        proofs[stage].recorded_ns + gpu_timers::internal::kSampleAgeNs);
    if (completion_fallback[stage]) cached.valid_until_ns = (std::min)(cached.valid_until_ns,
        completions[stage].recorded_ns + gpu_timers::internal::kSampleAgeNs);
    if (adaptive_completions[stage] != nullptr) cached.valid_until_ns = (std::min)(cached.valid_until_ns,
        adaptive_completions[stage]->recorded_ns + gpu_timers::internal::kSampleAgeNs);
  }
  if (delivery.consumer != MonitorConsumer::NONE) {
    cached.valid_until_ns = (std::min)(cached.valid_until_ns, delivery.accepted_ns + gpu_timers::internal::kSampleAgeNs);
  }
  cached.complete = need_monitor;
  cached.chain_available = need_monitor && include_chain;
  ++cached.refreshes;
  return cached;
}

inline ui::StatusCard CurrentOutputCard(reshade::api::effect_runtime* runtime,
    const std::optional<fg::xefg::StatusSnapshot>& xefg) {
  // Never borrow another effect runtime's HUD, even on the same device.
  if (runtime == nullptr || runtime != monitor_runtime.load()) {
    return ui::ComputeStatusCard(ProjectSelectedCardInputs(
        {.verdict = ComputeNrVerdict(CollectFunnelInputs(std::nullopt))}, false, nullptr));
  }
  UpdateMonitorCadence(runtime);
  return RefreshMonitorSnapshot(monitor_requested.load(), &xefg, !ui_runtime_monitor_state.minimal).card;
}

// The existing status cache also supplies the detail of the shared
// keyboard/controller operation toast. Never label a request as delivered.
inline std::string ReadOperationFeedback(reshade::api::effect_runtime* runtime,bool frame_generation) {
  const auto xefg=runtime&&runtime==monitor_runtime.load()?ReadSelectedXefgStatus(runtime):std::nullopt;
  if(!frame_generation){
    char text[256]{};
    ui::FormatCardTitle(text,sizeof(text),CurrentOutputCard(runtime,xefg));
    return text;
  }
  if(!runtime||runtime!=monitor_runtime.load())return ui::Tr("Pending confirmation");
  UpdateMonitorCadence(runtime);
  const auto& result=RefreshMonitorSnapshot(monitor_requested.load(),&xefg,false);
  if(result.summary.fg.empty()||result.summary.fg=="—")return ui::Tr("Pending confirmation");
  return result.summary.fg;
}

inline void SaveMonitorVisibility() {
  if (!monitor_visibility_dirty.load()) return;
  {
    std::shared_lock config_lock(present_restore_configuration.mutex);
    if (!present_restore_configuration.global_writable) return;
  }
  std::optional<bool> visible_preference;
  {
    std::unique_lock visibility_lock(monitor_visibility_mutex);
    if (monitor_visibility_dirty.exchange(false)) {
      visible_preference = monitor_visible_preference.load();
    }
  }
  if (visible_preference.has_value()) {
    configuration::Set(nullptr, kConfigSection, "UiMonitorVisible", *visible_preference);
  }
}

inline void SaveMonitorSettings() {
  SaveMonitorVisibility();
  if (!ui_monitor_geometry_dirty || ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsAnyItemActive()) return;
  {
    std::shared_lock config_lock(present_restore_configuration.mutex);
    if (!present_restore_configuration.global_writable) return;
  }
  ++ui_monitor_save_batches;
  const auto& state = ui_runtime_monitor_state;
  const auto& geometry = state.geometry;
  if (geometry.valid) {
    configuration::Set(nullptr, kConfigSection, "UiMonitorX", geometry.position.x);
    configuration::Set(nullptr, kConfigSection, "UiMonitorY", geometry.position.y);
    configuration::Set(nullptr, kConfigSection, "UiMonitorWidth", geometry.size.x);
    configuration::Set(nullptr, kConfigSection, "UiMonitorHeight", geometry.size.y);
    configuration::Set(nullptr, kConfigSection, "UiMonitorScale", geometry.ui_scale);
  }
  configuration::Set(nullptr, kConfigSection, "UiMonitorPinned", state.pin);
  configuration::Set(nullptr, kConfigSection, "UiMonitorDetailed", state.detailed);
  configuration::Set(nullptr, kConfigSection, "UiMonitorMinimal", state.minimal);
  configuration::Set(nullptr, kConfigSection, "UiMonitorAutoFit", state.auto_fit);
  configuration::Set(nullptr, kConfigSection, "UiMonitorOpacity", state.background_opacity);
  configuration::Set(nullptr, kConfigSection, "UiMonitorTrends", state.trends);
  configuration::Set(nullptr, kConfigSection, "UiMonitorHistorySeconds", state.history_seconds);
  configuration::Set(nullptr, kConfigSection, "UiMonitorTrendMask", state.trend_mask);
  configuration::Set(nullptr, kConfigSection, "UiMonitorAnchor", state.anchor);
  configuration::Set(nullptr, kConfigSection, "UiMonitorOffsetX", state.offset.x);
  configuration::Set(nullptr, kConfigSection, "UiMonitorOffsetY", state.offset.y);
  ui_monitor_geometry_dirty = false;
  ui_monitor_saved_pin = state.pin;
  ui_monitor_saved_detailed = state.detailed;
  ui_monitor_saved_minimal = state.minimal;
}

inline void RestoreMonitorModeDefaults() {
  auto& state = ui_runtime_monitor_state;
  state.minimal = true;
  state.detailed = false;
  state.trends = false;
  state.custom=false;
  ui_monitor_layout_session.restore_custom=false;
  monitor_layout_runtime::PersistSelection();
  state.background_opacity = ui::kDefaultMinimalBackgroundOpacity;
  state.fit_content = state.auto_fit;
  ui_monitor_geometry_dirty = true;
  monitor_settings_epoch.fetch_add(1);
  configuration::Set(nullptr, kConfigSection, "UiMonitorMinimal", state.minimal);
  configuration::Set(nullptr, kConfigSection, "UiMonitorDetailed", state.detailed);
  configuration::Set(nullptr, kConfigSection, "UiMonitorTrends", state.trends);
  configuration::Set(nullptr, kConfigSection, "UiMonitorOpacity", state.background_opacity);
}

inline void PrepareMonitorHistory(bool record_history) {
  auto& history = monitor_history;
  const auto history_epoch = monitor_history_epoch.load();
  const auto configuration = configuration_generation.load();
  if (history.configuration != UINT64_MAX && (history.configuration != configuration
      || history.epoch != history_epoch || history.active != record_history)) {
    history.values.BeginSegment();
    history.latest = {};
    history.contracts = {};
    history.summed = {};
    // Old GPU samples remain in their segment; queued samples belong to the
    // previous contract and cannot seed a current number after the switch.
    history.reset_cursor = true;
    monitor_snapshot.attempted_ns = 0;
  }
  // Visibility, F11 and trend toggles stop sampling but do not erase the
  // previous time axis. The next valid sample naturally leaves a gap.
  history.epoch = history_epoch;
  history.configuration = configuration;
  history.active = record_history;
  gpu_timers::monitor_events.enabled = record_history;
}

#if defined(NR_NEXUS_DEV_CONTROL)
enum class MonitorRenderProbeMode : uint64_t { OFF, NORMAL, NO_DRAW };
struct MonitorRenderProbeTotals {
  uint64_t frames = 0, draw_frames = 0, skipped_frames = 0;
  uint64_t prep_wall_ns = 0, draw_wall_ns = 0;
  uint64_t prep_thread_cpu_100ns = 0, draw_thread_cpu_100ns = 0;
  uint64_t prep_thread_cycles = 0, draw_thread_cycles = 0;
  uint64_t cpu_samples = 0, cycle_samples = 0;
};
struct MonitorRenderProbe {
  std::shared_mutex mutex;
  // Low bits select the mode; the remainder identifies the measurement
  // boundary. Completed frames from before a control change are not counted.
  std::atomic<uint64_t> control{0};
  MonitorRenderProbeTotals totals;
  std::atomic<uint64_t> missed_samples{0};
};
inline MonitorRenderProbe monitor_render_probe;
#endif

inline void DrawIndependentMonitor(reshade::api::effect_runtime* runtime, bool menu) {
  if (!menu && !MenuOpen()) {
    ui_monitor_edit_requested = false;
  }
  auto& layout_session=ui_monitor_layout_session;
  const bool editor_visible=MonitorLayoutVisible(menu);
  if(editor_visible&&!layout_session.position_preview)return;
  const bool layout_preview=editor_visible&&layout_session.position_preview;
  if (shutting_down.load() || (!monitor_requested.load()&&!layout_preview)) return;
  auto& draw_state=layout_preview?layout_session.draft_state:ui_runtime_monitor_state;
  const auto* owner = monitor_runtime.load();
  if (runtime != nullptr && owner != nullptr && runtime != owner) return;
  const auto epoch = monitor_observation_epoch.load();
  if (ui_monitor_seen_epoch != epoch) {
    ui_monitor_seen_epoch = epoch;
    ui_monitor_drawn_frame = -1;
    ui_monitor_was_interactive = false;
    monitor_snapshot.attempted_ns = 0;
  }
  if (ui_monitor_drawn_frame == ImGui::GetFrameCount()) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto probe_control = monitor_render_probe.control.load(std::memory_order_acquire);
  const auto probe_mode = static_cast<MonitorRenderProbeMode>(probe_control & 3u);
  const bool probe_active = probe_mode != MonitorRenderProbeMode::OFF;
  const bool probe_no_draw = probe_mode == MonitorRenderProbeMode::NO_DRAW;
  struct ProbeClock {
    uint64_t wall_ns = 0, thread_cpu_100ns = 0, thread_cycles = 0;
    bool cpu_valid = false, cycles_valid = false;
  };
  const auto read_probe_clock = [&] {
    ProbeClock sample;
    if (probe_active) {
      sample.wall_ns = SteadyNowNs();
      FILETIME created{}, exited{}, kernel{}, user{};
      sample.cpu_valid = GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user) != FALSE;
      sample.thread_cpu_100ns = ((uint64_t{kernel.dwHighDateTime} << 32) | kernel.dwLowDateTime)
          + ((uint64_t{user.dwHighDateTime} << 32) | user.dwLowDateTime);
      sample.cycles_valid = QueryThreadCycleTime(GetCurrentThread(), &sample.thread_cycles) != FALSE;
    }
    return sample;
  };
  const auto prep_begin = read_probe_clock();
#endif
  RefreshUiLanguage();
  const bool record_history = draw_state.trends&&!draw_state.custom&&!layout_preview;
  PrepareMonitorHistory(record_history);
  UpdateMonitorCadence(runtime);
  const bool interactive = layout_preview || (ui_monitor_edit_requested && (menu || MenuOpen()));
  if (!interactive && runtime != nullptr) {
    const auto window = static_cast<HWND>(runtime->get_hwnd());
    // A hidden swapchain's last image can be stretched when its window first appears.
    if (IsWindow(window) && !IsWindowVisible(window)) {
      // Keep the monitor state warm without drawing.
      RefreshMonitorSnapshot(true, nullptr, !draw_state.minimal&&!draw_state.custom);
      if (++ui_monitor_hidden_requests == 1) {
        const auto extent = ImGui::GetIO().DisplaySize;
        std::ostringstream message;
        message << "passive monitor deferred on hidden window, viewport=" << extent.x << 'x' << extent.y;
        Log(reshade::log::level::debug, message.str());
      }
      return;
    }
  }
  const auto& snapshot = RefreshMonitorSnapshot(true, nullptr, interactive || (!draw_state.minimal&&!draw_state.custom));
  ui_monitor_drawn_frame = ImGui::GetFrameCount();
  ui::SetTheme(ui_theme_choice.load());
  draw_state.open = true;
  const bool previous_custom=draw_state.custom;
  monitor_snapshot.monitor.history = (record_history ? &monitor_history.values : nullptr);
  monitor_snapshot.monitor.now_ns = SteadyNowNs();
  // Only layout editing draws a title, so the passive path need not resolve
  // user bindings through Win32 on every displayed frame.
  if (interactive) {
    const auto binding = monitor_hotkey.load();
    monitor_snapshot.monitor.hotkey = (MonitorKeyConflict(binding) ? "" : VirtualKeyName(binding));
    const auto mode_binding = monitor_mode_key.load();
    monitor_snapshot.monitor.mode_hotkey = (MonitorModeKeyConflict(mode_binding) ? "" : VirtualKeyName(mode_binding));
  } else {
    monitor_snapshot.monitor.hotkey.clear();
    monitor_snapshot.monitor.mode_hotkey.clear();
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (!probe_no_draw && interactive && !ui_monitor_was_interactive && !ui::controller::gamepad_mode) ImGui::SetNextWindowFocus();
  ui_monitor_was_interactive = interactive && !probe_no_draw;
  const auto draw_begin = read_probe_clock();
  ui::MonitorActions actions;
  if (!probe_no_draw) {
    actions = ui::DrawRuntimeMonitor(snapshot.monitor, &draw_state, nullptr, interactive, true);
  }
  const auto draw_end = read_probe_clock();
#else
  if (interactive && !ui_monitor_was_interactive && !ui::controller::gamepad_mode) ImGui::SetNextWindowFocus();
  ui_monitor_was_interactive = interactive;
  const auto actions = ui::DrawRuntimeMonitor(snapshot.monitor, &draw_state, nullptr, interactive, true);
#endif
  if (ui_monitor_hidden_requests != 0) {
    const auto extent = ImGui::GetIO().DisplaySize;
    const auto size = draw_state.geometry.size;
    std::ostringstream message;
    message << "monitor drawn after hidden requests=" << std::exchange(ui_monitor_hidden_requests, 0)
            << ", viewport=" << extent.x << 'x' << extent.y << ", card=" << size.x << 'x' << size.y
            << ", interactive=" << interactive;
    Log(reshade::log::level::debug, message.str());
  }
  if (actions.open_diagnostics) {
    ui_open_diagnostics = true;
    ui_monitor_edit_requested = false;
  }
  if(actions.open_layout_editor) {
    ui_menu_page=static_cast<int>(ui::menu_navigation::Page::GENERAL);
    monitor_layout_runtime::StartEditor(nullptr);
  }
  if(layout_preview){
    layout_session.geometry_changed|=actions.settings_changed||(actions.geometry_changed&&ImGui::IsMouseDown(ImGuiMouseButton_Left));
    if(!draw_state.open){layout_session.position_preview=false;ui_monitor_edit_requested=false;}
  }else{
  if(previous_custom!=draw_state.custom) {
    layout_session.restore_custom=false;
    monitor_layout_runtime::PersistSelection();
  }
  if (!ui_runtime_monitor_state.open) {
    std::unique_lock visibility_lock(monitor_visibility_mutex);
    monitor_requested = false;
    monitor_visible_preference = false;
    monitor_visibility_dirty = true;
    gpu_timers::monitor_events.enabled = false;
    monitor_history.active = false;
    monitor_observation_epoch.fetch_add(1);
    monitor_history_epoch.fetch_add(1);
  }
  ui_monitor_geometry_dirty |= actions.geometry_changed || actions.settings_changed
      || ui_monitor_saved_pin != ui_runtime_monitor_state.pin
      || ui_monitor_saved_detailed != ui_runtime_monitor_state.detailed
      || ui_monitor_saved_minimal != ui_runtime_monitor_state.minimal;
  SaveMonitorSettings();
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (probe_active) {
    const auto prep_end = read_probe_clock();
    std::unique_lock lock(monitor_render_probe.mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
      monitor_render_probe.missed_samples.fetch_add(1, std::memory_order_relaxed);
    } else if (monitor_render_probe.control.load(std::memory_order_relaxed) == probe_control) {
      auto& totals = monitor_render_probe.totals;
      ++totals.frames;
      if (probe_no_draw) {
        ++totals.skipped_frames;
      } else {
        ++totals.draw_frames;
        totals.draw_wall_ns += draw_end.wall_ns - draw_begin.wall_ns;
      }
      totals.prep_wall_ns += draw_begin.wall_ns - prep_begin.wall_ns + prep_end.wall_ns - draw_end.wall_ns;
      if (prep_begin.cpu_valid && draw_begin.cpu_valid && draw_end.cpu_valid && prep_end.cpu_valid) {
        ++totals.cpu_samples;
        totals.prep_thread_cpu_100ns += draw_begin.thread_cpu_100ns - prep_begin.thread_cpu_100ns
            + prep_end.thread_cpu_100ns - draw_end.thread_cpu_100ns;
        if (!probe_no_draw) {
          totals.draw_thread_cpu_100ns += draw_end.thread_cpu_100ns - draw_begin.thread_cpu_100ns;
        }
      }
      if (prep_begin.cycles_valid && draw_begin.cycles_valid && draw_end.cycles_valid && prep_end.cycles_valid) {
        ++totals.cycle_samples;
        totals.prep_thread_cycles += draw_begin.thread_cycles - prep_begin.thread_cycles
            + prep_end.thread_cycles - draw_end.thread_cycles;
        if (!probe_no_draw) {
          totals.draw_thread_cycles += draw_end.thread_cycles - draw_begin.thread_cycles;
        }
      }
    }
  }
#endif
}
