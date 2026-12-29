/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Composed after the production configuration and monitor adapters. All calls
// belong to the selected ReShade frame callback, including with Home closed.
namespace dev_control {
using Json = presets::Json;
struct PendingFgSetting {
  Json request;
  Json response;
  std::shared_ptr<std::optional<bool>> saved;
};
inline std::optional<PendingFgSetting> pending_fg_setting;
inline Json pending_fullscreen;
inline ULONGLONG fullscreen_deadline = 0;

inline Json last_request;
inline Json last_receipt;

inline bool IsFoveatedLayoutSetting(std::string_view key) {
  return std::ranges::any_of(kFoveatedLayoutSettings, [key](const Setting* setting) { return key == setting->key; });
}

inline bool IsSceneSetting(std::string_view key) noexcept {
  return key == kSetSceneFeed.key || key == kSetScenePictureLayers.key || key == kSetSceneInterfaceStands.key
      || key == kSetMotionEstimator.key || key == kSetAmdFlowRefinement.key;
}

inline bool Allowed(std::string_view key) {
  constexpr std::string_view base[] = {
      "NeuralUplift", "NRDisableRelease", "NRHookPoint", "NRPasses", "NRFollowInputRes", "NRResolutionScale", "NREditReuse", kSetIndependentFg.key,
      kSetIndependentDxgiBackend.key, kSetDlssMfgModel.key, kSetIndependentVfgMultiplier.key, kSetIndependentFgOutputFps.key,
      kSetFrayxelHudProtection.key,
      kSetDlssMfgMultiplier.key, kSetDlssMfgDynamic.key, kSetDlssMfgDynamicMaximum.key, kSetDlssMfgDynamicTarget.key,
      kSetStreamlineLimiter.key, kSetStreamlineLimitFps.key,
      kSetIndependentVfgDynamic.key, kSetIndependentVfgDynamicMaximum.key, kSetIndependentFgDynamicTarget.key,
      kSetXeFGInterpolations.key, kSetXeFGHighMultiplierPacing.key,
      kSetIndependentXeFGDynamic.key, kSetIndependentXeFGDynamicMaximum.key,
      kSetIndependentVfgTargetLimit.key, kSetIndependentXeFGTargetLimit.key,
      "NRAdaptiveEnabled", "NRAdaptiveTargetFPS", "NRAdaptiveMinScale", "NRAdaptiveLevelCount", "NRAdaptiveLimitedResidency",
      kSetFoveatedEnabled.key, kSetLookUpsample.key,
      presets::ADAPTIVE_RESOURCE_STRATEGY_KEY,
      kSetLookAccumulationMode.key, kSetLookAccumulationMs.key, kSetLookAccumulationPreSR.key,
      "NRControlMaskEnabled",
      "NRControlMaskMode", "NRControlMaskBlendMode", "NRControlMaskRed", "NRControlMaskGreen",
      "NRControlMaskBlue", "NRControlMaskDepthNear", "NRControlMaskDepthFar",
      "NRControlMaskMotionEnabled", "NRControlMaskMotionStart", "NRControlMaskMotionEnd"};
  if (std::find(std::begin(base), std::end(base), key) != std::end(base)
      || IsDlssSrSetting(key) || IsSceneSetting(key) || IsHdrSetting(key) || IsFoveatedLayoutSetting(key)) return true;
  if (key.size() < 8 || !key.starts_with("NRPass") || key[6] < '2' || key[6] > '4') return false;
  constexpr std::string_view suffixes[] = {
      "Stage", "ResolutionMode", "ResolutionScale", "ControlMaskFollowPass1", "ControlMaskMode",
      "ControlMaskBlendMode", "ControlMaskRed", "ControlMaskGreen", "ControlMaskBlue",
      "ControlMaskDepthNear", "ControlMaskDepthFar", "ControlMaskMotionEnabled",
      "ControlMaskMotionStart", "ControlMaskMotionEnd",
      "LookFollowPass1", "EditAccumulationMode", "EditAccumulationMs", "EditAccumulationPreSR"};
  return std::find(std::begin(suffixes), std::end(suffixes), key.substr(7)) != std::end(suffixes);
}

inline bool IsReceiptOnlySetting(std::string_view key) noexcept {
  if (key == kSetFrayxelHudProtection.key
      || IsDlssSrSetting(key) || IsSceneSetting(key) || IsHdrSetting(key)
      || key == kSetXeFGInterpolations.key || key == kSetXeFGHighMultiplierPacing.key
      || key == kSetIndependentXeFGDynamic.key || key == kSetIndependentXeFGDynamicMaximum.key
      || key == kSetIndependentVfgMultiplier.key || key == kSetIndependentVfgDynamic.key
      || key == kSetIndependentVfgDynamicMaximum.key || key == kSetIndependentFgDynamicTarget.key
      || key == kSetIndependentVfgTargetLimit.key || key == kSetIndependentXeFGTargetLimit.key
      || key == kSetFoveatedEnabled.key || key == kSetLookUpsample.key || IsFoveatedLayoutSetting(key)) return true;
  // A mode switch reports its applied value without expanding every FG
  // trace status and its cached receipt with all four passes' settings.
  if (key.starts_with("NRPass") && key.size() > 7 && key.substr(7) == "LookFollowPass1") return true;
  return std::ranges::any_of(look::kAccumulationKeys, [key](const auto& fields) {
    return key == fields.mode || key == fields.time || key == fields.pre_sr;
  });
}

inline Json Identity() {
  gpu_comparison::Identity identity;
  comparison_ui::CaptureSettings(&identity);
  return {{"configuration_generation", identity.configuration_generation}, {"config_epoch", identity.config_epoch},
      {"settings_hash", identity.settings_hash}, {"resolution_hash", identity.resolution_hash},
      {"route", identity.route}, {"fg", identity.fg},
      {"experiments", {{"adaptive_feature_mode", static_cast<uint32_t>(adaptive_feature_mode.load())},
          {"bridge_adaptive_experiment", bridge_adaptive_experiment.load()},
          {"edit_reuse_adaptive_experiment", edit_reuse_adaptive_experiment.load()},
          {"edit_reuse_fg_experiment", edit_reuse_fg_experiment.load()},
          {"edit_reuse_adaptive_evidence", "requested_enabled_not_activation"}}}};
}

inline Json ProcessIdentityState() {
  FILETIME created{}, exited{}, kernel{}, user{};
  const bool process_known = GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) != FALSE;
  return {{"pid", GetCurrentProcessId()},
      {"process_created", process_known ? Json(std::to_string((uint64_t{created.dwHighDateTime} << 32) | created.dwLowDateTime)) : Json(nullptr)}};
}

inline void AppendVulkanAttachmentSites(Json& row, const vk::NativeWsiDevice& owner, uint64_t configuration) {
  using Site = vk::DevAttachmentSite;
  constexpr const char* bins[] = {"other", "scaled", "exact"};
  constexpr const char* steps[] = {"begin", "scan", "area", "pass", "depth", "registered", "framebuffer", "view", "copyable"};
  row["device_game_queue"] = owner.dispatch.game_queue != VK_NULL_HANDLE;
  const auto& sites = owner.dev_attachment_sites;
  std::unique_lock lock(sites.mutex, std::try_to_lock);
  if (!lock) return;
  for (size_t i = 0; i < sites.samples.size(); ++i) {
    const auto& hit = sites.samples[i];
    if (hit.configuration.load(std::memory_order_relaxed) != configuration) continue;
    const auto& site = hit.value;
    const auto& area = site.area;
    auto& item = row["device_sites"][bins[i]];
    item = {{"reached", steps[site.step]}, {"area", {area.offset.x, area.offset.y, area.extent.width, area.extent.height}}};
    if (site.step < Site::PASS) continue;
    const auto& d = site.depth;
    item["attachments"] = d.count;
    item["pass_next"] = d.pass_next;
    if (d.index != VK_ATTACHMENT_UNUSED) {
      item["depth"] = {{"index", d.index}, {"multiple", d.multiple}, {"format", d.format},
          {"store", d.store}, {"flags", d.flags}, {"samples", d.samples}, {"final_layout", d.final_layout},
          {"reference_layout", d.reference_layout}, {"reference_aspects", d.reference_aspects}, {"view_mask", d.view_mask},
          {"subpass_next", d.subpass_next}, {"reference_next", d.reference_next}, {"attachment_next", d.attachment_next}};
    }
    if (site.step >= Site::VIEW) {
      item["view"] = {{"format", site.view_format}, {"aspects", site.aspects}, {"mip", site.mip}, {"layer", site.layer},
          {"writable", site.writable}, {"layout_ok", site.layout_ok}};
      item["resource"] = {{"type", site.type}, {"usage", site.usage}, {"copy_source", site.copy_src},
          {"size", {site.width, site.height}}, {"levels", site.levels}, {"layers", site.layers}, {"samples", site.samples}};
    }
  }
}

// Sample only on explicit DEV requests. Missing sections mean unavailable,
// including when a producer is updating that section during this request.
inline Json VulkanAttachmentDepth(uint64_t configuration) {
  auto rows = Json::array();
  std::shared_lock windows(vk::present_windows.mutex, std::try_to_lock);
  if (!windows) return nullptr;
  const auto generation = scene_feed::Generation();
  for (const auto& [_, window] : vk::present_windows.windows) {
    const auto& id = window->identity;
    auto& row = rows.emplace_back(Json{{"output_generation", id.generation},
        {"size", {window->extent.width, window->extent.height}}});
    {
      std::shared_lock devices(vk::native_wsi_mutex, std::try_to_lock);
      if (devices) {
        const auto device = vk::native_wsi_devices.find(id.device);
        if (device != vk::native_wsi_devices.end()) {
          const auto& owner = *device->second;
          row["device_classic_pass_seen"] = owner.dev_classic_pass.load(std::memory_order_relaxed) == configuration;
          row["device_copyable_depth_seen"] = owner.dev_copyable_depth.load(std::memory_order_relaxed) == configuration;
          AppendVulkanAttachmentSites(row, owner, configuration);
        }
      }
    }
    uint64_t acquire = 0;
    {
      std::unique_lock census(vk::attachment_depth_mutex, std::try_to_lock);
      if (!census) continue;
      const auto entry = vk::attachment_depth_windows.find({id.device, id.generation});
      const bool current = entry != vk::attachment_depth_windows.end()
          && entry->second.configuration == configuration && entry->second.discovery_generation == generation;
      row["tracking"] = current;
      if (!current) continue;
      const auto& state = entry->second;
      acquire = state.dev_accepted_acquire;
      row.update({{"accepted_acquire", acquire}, {"submitted_uses", state.dev_submitted_uses},
          {"recorded_uses", state.dev_recorded_uses}, {"foreign_uses", state.dev_foreign_uses},
          {"sdk_silence_remaining", 0u}, {"sdk_depth_fed", state.census.SdkDepthFed()},
          {"tracked_targets", state.census.TrackedTargets()},
          {"selected", state.census.HasSelection()}, {"copy_requested_acquire", state.dev_copy_requested_acquire}});
      if (state.dev_copy_requested_acquire) row["copy_direction_known"] = state.dev_direction_known;
    }
    std::shared_lock slots(window->native_guides_mutex, std::try_to_lock);
    if (!slots || !acquire) continue;
    for (const auto& slot : window->images) {
      if (slot.presented_acquire != acquire) continue;
      bool recorded = false, submitted = false;
      for (const auto& copy : slot.attachment_depth) {
        if (copy->acquire != acquire || copy->discovery_generation != generation || !copy->guides.depth.buffer) continue;
        recorded = true;
        submitted |= copy->proof->latest.load(std::memory_order_acquire) != 0;
      }
      if (recorded || slot.acquire_id == acquire) {
        row["snapshot_recorded"] = recorded;
        row["snapshot_submitted"] = submitted;
      }
      break;
    }
  }
  return rows;
}

inline Json Snapshot(bool include_spatial = false) {
  auto state = ProcessIdentityState();
  state.update({{"version", kAddonVersion}, {"available", false}, {"reason", "runtime_busy"}});
  const auto roi = screenshot::GetInlineRestoreStatus();
  state["inline_restore_roi"] = {{"capture_id", roi.capture_id}, {"status", roi.status},
      {"reason", roi.reason}, {"serial", roi.serial}};
  RuntimeTryLock lock(runtime_mutex);
  if (!lock.owns_lock()) return state;
  const auto identity = Identity();
  const auto now = SteadyNowNs();
  {
    namespace lv = ui::layer_view;
    const auto requested = lv::GetRequest();
    if (requested.mode != lv::Mode::OFF) {
      {
        std::lock_guard gui_lock(lv::gui_mutex);
        for (const auto& [runtime, surface] : lv::gui_surfaces) {
          if (!surface.final_vk) continue;
          state["layer_view_final_vk"] = {{"imported_sequence", surface.imported_sequence},
              {"signaled_sequence", surface.signaled_sequence}, {"published_sequence", surface.published_sequence},
              {"next_fence", surface.next_value}, {"completed_fence", surface.device->get_completed_fence_value(surface.fence)},
              {"retained_reads", surface.reads.size()}};
        }
      }
      if (const auto preview = lv::ReadPreview(requested.consumer)) {
        if (preview->history_status) {
          state["layer_view_history"] = {{"consumer", static_cast<uint32_t>(preview->details.consumer)},
              {"sequence", preview->details.sequence}, {"epoch", preview->details.epoch},
              {"status", preview->history_status}, {"copied_current", preview->history_copied},
              {"reset", preview->details.reset}};
        }
      }
    }
  }
  Json settings = Json::object();
  settings[kSetFullscreenMode.key] = static_cast<uint32_t>(kSetFullscreenMode.Get());
  if (const auto source = bridge::ReadSourceIdentity()) {
    settings[kSetCarrierQueueLimit.key] = static_cast<uint32_t>(kSetCarrierQueueLimit.Get());
    state["carrier_queue_limit"] = source->carrier_queue_limit ? Json(source->carrier_queue_limit) : Json(nullptr);
  }
  for (const auto& group : kSettingSections) {
    for (const auto* setting : group) {
      if (Allowed(setting->key) && !IsReceiptOnlySetting(setting->key)) {
        settings[setting->key] = preset_ui::ReadSetting(setting->key);
      }
    }
  }
  for (const auto& setting : preset_ui::kExtraSettings) {
    if (Allowed(setting.key)) settings[setting.key] = preset_ui::ReadSetting(setting.key);
  }
  const auto plan = RequestedStagePlan();
  const auto configuration = configuration_generation.load(std::memory_order_relaxed);
  Json passes = Json::array();
  Json masks = Json::array();
  for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
    look::AcceptedPassReceipt look_receipt;
    const auto look_status = look::ReadAcceptedStatus(pass, configuration, now, &look_receipt);
    const auto& look_source = look_receipt.frame.source;
    const auto& look_output = look_receipt.frame.output;
    const char* history = "unobserved";
    switch (look_status) {
      case look::Status::BUILDING: history = "building"; break;
      case look::Status::MISSING: history = "missing"; break;
      case look::Status::NATIVE: history = "native"; break;
      case look::Status::AMD: history = "amd"; break;
      case look::Status::NVIDIA: history = "nvidia"; break;
      case look::Status::LOW_GRID_X2: history = "low_grid_x2"; break;
      case look::Status::TERMINAL_X2: history = "terminal_x2"; break;
      default: break;
    }
    Json accumulation{{"history", history}};
    if (look_status != look::Status::NONE) {
      accumulation.update({{"recorded_ns", look_receipt.recorded_ns}, {"configuration", configuration},
          {"source", {{"kind", static_cast<uint32_t>(look_source.kind)}, {"id", look_source.source},
              {"generation", look_source.generation}, {"sequence", look_source.sequence}, {"epoch", look_source.output_epoch}}},
          {"output", {{"swapchain", look_output.swapchain}, {"device", look_output.device}, {"generation", look_output.generation}}}});
    }
    passes.push_back({{"pass", pass + 1}, {"requested", stage_plan::Name(plan.requested[pass])},
        {"effective", plan.valid ? Json(stage_plan::Name(plan.effective[pass])) : Json(nullptr)},
        {"accumulation_delivery", std::move(accumulation)}});
    const auto mask = ResolveControlMaskParameters(pass);
    masks.push_back({{"pass", pass + 1}, {"mode", mask.mode}, {"blend_mode", mask.blend_mode},
        {"rgb", mask.rgb}, {"depth_near", mask.depth_near}, {"depth_far", mask.depth_far},
        {"motion_enabled", mask.motion_enabled}, {"motion_start", mask.motion_start}, {"motion_end", mask.motion_end},
        {"evidence", "resolved_configuration_not_execution"}});
  }
  Json stages = Json::array();
  for (size_t index = 0; index < stage_telemetry.size(); ++index) {
    const auto& stats = stage_telemetry[index];
    const auto& observed = stats.last_evaluate;
    Json completion{{"current", false}};
    const gpu_timers::Stats* latest = nullptr;
    if (plan.valid) {
      for (uint32_t group = 0; group < plan.group_count; ++group) {
        if (static_cast<size_t>(plan.groups[group].stage) != index) continue;
        for (const auto* sample : {&gpu_timers::stage_stats[index], &gpu_timers::execution_stats[index], &gpu_timers::completed_stats[index]}) {
          if (CurrentCompletedGroup(*sample, plan.groups[group], now)
              && (latest == nullptr || latest->sequence < sample->sequence)) latest = sample;
        }
      }
    }
    if (latest != nullptr) {
      Json completed_passes = Json::array();
      for (const auto& pass : latest->passes) {
        if (pass.id >= kMaxNrPasses || pass.state != gpu_timers::SampleState::VALID) continue;
        Json observed_pass{{"pass", pass.id + 1}, {"width", pass.width}, {"height", pass.height},
            {"model_request", pass.model}, {"internal_model", nullptr},
            {"look_us", pass.look_measured ? Json(pass.look_us) : Json(nullptr)}, {"resolve_us", pass.resolve_us}, {"eval_us", pass.eval_us}};
        if (include_spatial) {
          const char* layout = "regular";
          using gpu_timers::SpatialLayout;
          switch (pass.spatial.layout) {
            case SpatialLayout::CENTER: layout = "center"; break;
            case SpatialLayout::PATH: layout = "path"; break;
            case SpatialLayout::GUIDES: layout = "guides"; break;
            case SpatialLayout::RESOURCE: layout = "resource"; break;
            case SpatialLayout::SIZE: layout = "size"; break;
            case SpatialLayout::RETRY: layout = "retry"; break;
            case SpatialLayout::NOT_REQUESTED: break;
          }
          observed_pass["spatial_layout"] = layout;
          observed_pass["global_work_size"] = (pass.spatial.global_width != 0 && pass.spatial.global_height != 0
              ? Json::array({pass.spatial.global_width, pass.spatial.global_height}) : Json(nullptr));
        }
        completed_passes.push_back(std::move(observed_pass));
      }
      completion = {{"current", true}, {"sequence", latest->sequence}, {"recorded_ns", latest->recorded_ns},
          {"completed_ns", latest->measured_ns}, {"width", latest->width}, {"height", latest->height},
          {"passes", std::move(completed_passes)}};
      if (include_spatial) {
        // Only a raw timing from this exact completed recording belongs to this receipt.
        const auto& raw = gpu_timers::completed_stats[index];
        const bool timed = raw.sequence == latest->sequence && raw.recorded_ns == latest->recorded_ns && raw.total_us != 0;
        completion["gpu_total_us"] = (timed ? Json(raw.total_us) : Json(nullptr));
        completion["chain_look_us"] = (timed && raw.chain_look_measured ? Json(raw.chain_look_us) : Json(nullptr));
        completion["chain_reference_us"] = (
            timed && raw.chain_reference_measured ? Json(raw.chain_reference_us) : Json(nullptr));
        const auto& work = latest->look_work;
        const bool accepted = work.receipt != nullptr && work.receipt->verdict.load() == look::ColorAcceptance::ACCEPTED;
        Json participants = Json::array();
        for (uint32_t pass = 0; pass < kMaxNrPasses; ++pass) {
          if ((work.pass_mask & (1u << pass)) != 0u) participants.push_back(pass + 1u);
        }
        completion["look_history"] = {{"placement", work.pass_mask == 0u ? "none" : work.chain_exit ? "chain_exit" : "per_pass"},
            {"passes", std::move(participants)}, {"color_accepted", accepted},
            {"observations", accepted ? Json(work.observation_count) : Json(nullptr)},
            {"transports", accepted ? Json(work.transport_count) : Json(nullptr)}};
      }
    }
    stages.push_back({{"stage", stage_plan::Name(static_cast<stage_plan::Stage>(index))},
        {"groups", stats.groups}, {"evaluates", stats.evaluates}, {"accepted", stats.accepted},
        {"last_evaluate", {{"sequence", observed.sequence}, {"observed_ns", observed.observed_ns},
            {"api_returned", observed.api_returned}, {"result", static_cast<uint32_t>(observed.result)},
            {"pass", observed.pass + 1}, {"requested", stage_plan::Name(observed.requested)},
            {"planned", stage_plan::Name(observed.planned)},
            {"guides_accepted", observed.scene.usable},
            {"motion", scene_feed::Name(observed.scene.motion)}, {"depth", scene_feed::Name(observed.scene.depth)},
            {"gpu_complete", false}}},
        {"completion", std::move(completion)}});
  }
  const auto adaptive = CopyAdaptiveStatus();
  Json sizes = Json::object();
  for (const auto& [name, values] : {std::pair{"upper", &adaptive.upper}, {"requested", &adaptive.requested}, {"applied", &adaptive.applied}}) {
    sizes[name] = Json::array();
    for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
      sizes[name].push_back({{"pass", pass + 1}, {"width", (*values)[pass].width}, {"height", (*values)[pass].height}});
    }
  }
  const auto selected_output = MatchRuntimeOutput(monitor_runtime.load());
  const auto output = output_framerate::Read(selected_output, now);
  // A routed SDK view can differ from the registered application swapchain.
  // Never substitute a submission rate or a different output for a missing group.
  Json independent_fg = nullptr;
  Json streamline = nullptr;
  if (selected_output && output.output == selected_output && independent_fg_enabled.load(std::memory_order_relaxed)) {
    const auto registration = selected_output.view == 0 ? selected_output
        : output_framerate::FindPresentColorOwnerForRoute(selected_output);
    const auto entry = present_streams.find(reinterpret_cast<const void*>(registration.swapchain));
    if (registration && entry != present_streams.end()) {
      const auto& stream = entry->second;
      const auto& actual = stream.temporal_fg_ui;
      const bool current = stream.application_output == selected_output && stream.temporal_fg_owner
          && stream.temporal_registered_frontend
          && output_framerate::internal::Fresh(stream.temporal_fg_status_ns, now, output_framerate::PresenterCadence::STALE_NS);
      // The frontend can report DISABLED without submitting any SDK group.
      if (current && stream.temporal_fg_status) {
        independent_fg = {{"output_generation", selected_output.generation}, {"sampled_ns", stream.temporal_fg_status_ns},
            {"installed_engine", actual.installed_engine ? Json(static_cast<uint32_t>(*actual.installed_engine)) : Json(nullptr)},
            {"window_result", static_cast<uint32_t>(*stream.temporal_fg_status)},
            {"disabled", stream.temporal_fg_status == temporal_backend::WindowResult::DISABLED},
            {"first_color_read_submitted", actual.first_color_read_submitted},
            {"generation_scheduled", actual.generation_scheduled}};
      }
      if (current && !actual.dlss_game_streamline && actual.dlss_rate) {
        const auto group = MonitorStreamlineGroup::FromIndependent(
            actual, stream.temporal_fg_status == temporal_backend::WindowResult::DISABLED);
        if (group && !group->disabled) {
          const auto& rate = *actual.dlss_rate;
          streamline = {{"output_generation", selected_output.generation}, {"sampled_ns", stream.temporal_fg_status_ns},
              {"installed_model", actual.dlss ? Json(actual.dlss->model) : Json(nullptr)},
              {"sdk_group_multiplier", group->delivered ? Json(group->delivered) : Json(nullptr)},
              {"submitted_multiplier", group->submitted ? Json(group->submitted) : Json(nullptr)},
              {"dynamic", group->dynamic}, {"driver_dynamic", rate.driver_status_valid ? Json(rate.driver_dynamic) : Json(nullptr)},
              {"startup_maximum", rate.startup_maximum}, {"dynamic_refused", rate.dynamic_refused},
              {"tensor_requested", rate.tensor_requested},
              {"tensor_active", group->delivered > 1 && rate.tensor_active},
              {"reflex_limit_us", rate.reflex_limit_us}, {"reflex_limit_refused", rate.reflex_limit_refused},
              {"native_vrr_preset_fps", rate.native_vrr_fps}};
        }
      }
    }
  }
  Json nvidia_vfg = nullptr;
  if (const auto selected = present_streams.find(reinterpret_cast<const void*>(selected_output.swapchain));
      selected_output && selected != present_streams.end() && selected->second.application_output == selected_output
      && selected->second.temporal_fg_owner && selected->second.temporal_vfg_status.has_value()) {
    const auto& stream = selected->second;
    const auto& receipt = *stream.temporal_vfg_status;
    if (stream.temporal_fg_status_ns > 0 && now >= stream.temporal_fg_status_ns
        && now - stream.temporal_fg_status_ns <= output_framerate::PresenterCadence::STALE_NS) {
      nvidia_vfg = {{"presenter_generation", receipt.generation}, {"availability", static_cast<uint32_t>(receipt.availability)},
          {"model", receipt.model}, {"multiplier", receipt.multiplier}, {"generated_presents_accepted", receipt.generated_presents},
          {"application_present_flags", receipt.present_flags}, {"preparation", static_cast<uint32_t>(receipt.preparation)},
          {"prepared_sources", receipt.prepared_sources}, {"scheduled_pairs", receipt.scheduled_pairs},
          {"runtime_result", receipt.runtime_result}, {"sampled_ns", stream.temporal_fg_status_ns}};
    }
  }
  const auto fg_environment = ReadEditReuseFgEnvironmentLocked();
  Json native_evaluate = nullptr;
  if (edit_reuse_enabled.load() && edit_reuse_fg_experiment.load()) {
    const auto observed = fg::native_options::frame_source::Snapshot().evaluations;
    native_evaluate = {{"feature_order", {sl::kFeatureDLSS, sl::kFeatureDLSS_RR, sl::kFeatureDLSS_G, "other"}},
        {"feature_calls", {observed.features[0].enters, observed.features[1].enters,
            observed.features[2].enters, observed.features[3].enters}},
        {"ngx_fg_calls", observed.ngx_fg_calls}, {"ngx_fg_under_dlssg", observed.ngx_fg_under_dlssg},
        {"evidence", "cpu_calls_only"}};
  }
  edit_fg_observation::Snapshot fg_observed;
  edit_fg_observation::CopySnapshot(&fg_observed);
  const auto resource_identity = [](const edit_fg_observation::ResourceIdentity& resource) {
    return Json{{"raw", resource.raw}, {"canonical", resource.canonical},
        {"canonical_available", resource.canonical != 0}};
  };
  const auto recording_identity = [](const edit_fg_observation::RecordingIdentity& recording) {
    Json identity{{"raw", recording.raw}, {"list_id", recording.list_id}, {"generation", recording.generation},
        {"identity_available", recording.list_id != 0 && recording.generation != 0}};
    if (recording.reshade_base != 0) {
      identity["reshade_base"] = recording.reshade_base;
    }
    return identity;
  };
  const auto source_observation = [&](const edit_fg_observation::SrCopyback& source) {
    return Json{{"handle", source.source_handle}, {"generation", source.source_generation},
        {"sequence", source.sr_sequence}, {"reused", source.reused},
        {"output", resource_identity(source.output)}, {"size", {source.width, source.height}}, {"format", source.format},
        {"recording", recording_identity(source.recording)},
        {"environment_provider", source.environment_provider}, {"environment_context", source.environment_context},
        {"environment_generation", source.environment_generation}};
  };
  const char* fg_observation_state = "disabled";
  switch (fg_observed.state) {
    case edit_fg_observation::State::DISABLED: break;
    case edit_fg_observation::State::ARMED: fg_observation_state = "armed"; break;
    case edit_fg_observation::State::CAPTURING: fg_observation_state = "capturing"; break;
    case edit_fg_observation::State::STOPPED: fg_observation_state = "stopped"; break;
  }
  Json fg_observation_events = Json::array();
  for (uint32_t index = 0; index < fg_observed.count; ++index) {
#if defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
    // The dedicated output probe needs its SDK receipts, not a second full
    // metadata trace. Keep a labeled prefix within the unchanged pipe limit.
    if (index == 16) break;
#endif
    const auto& observed = fg_observed.events[index];
    Json event{{"sequence", observed.sequence}, {"observed_ns", observed.observed_ns},
        {"thread_id", observed.thread_id}};
    switch (observed.kind) {
      case edit_fg_observation::Kind::SOURCE_SUCCESS:
        event["kind"] = "source_success";
        event["source"] = {{"handle", observed.sr.source_handle},
            {"generation", observed.sr.source_generation}, {"sequence", observed.sr.sr_sequence}};
        break;
      case edit_fg_observation::Kind::SR_COPYBACK:
        event["kind"] = "sr_copyback_recorded";
        event["source"] = source_observation(observed.sr);
        break;
      case edit_fg_observation::Kind::NATIVE_FG_ENTRY: {
        const auto& native = observed.native_fg;
        event["kind"] = "native_fg_entry";
        event["call_id"] = observed.call_id;
        event["native"] = {{"handle", native.handle}, {"environment_generation", native.generation},
            {"slot", native.slot}, {"c_export", native.c_export},
            {"recording", recording_identity(native.recording)},
            {"backbuffer", resource_identity(native.backbuffer)}, {"hudless", resource_identity(native.hudless)},
            {"ui", resource_identity(native.ui)}, {"ui_alpha", resource_identity(native.ui_alpha)},
            {"ui_mode", native.has_ui_mode ? Json(native.ui_mode) : Json(nullptr)},
            {"frame_id", native.has_frame_id ? Json(native.frame_id) : Json(nullptr)}};
        break;
      }
      case edit_fg_observation::Kind::XEFG_TAG_ENTRY: {
        const auto& tag = observed.xefg_tag;
        event["kind"] = "xefg_tag_entry";
        event["call_id"] = observed.call_id;
        event["tag"] = {{"sdk_context", tag.sdk_context}, {"sdk_slot", tag.sdk_slot},
            {"context_identity", tag.context_identity},
            {"epoch", tag.epoch}, {"generation", tag.generation}, {"present_id", tag.present_id},
            {"type", tag.type}, {"validity", tag.validity}, {"resource", resource_identity(tag.resource)},
            {"recording", recording_identity(tag.recording)}, {"base", {tag.base_x, tag.base_y}},
            {"size", {tag.width, tag.height}}, {"resource_state", tag.resource_state},
            {"ui_mode", tag.ui_mode}, {"ui_composition", tag.ui_composition}};
        break;
      }
      case edit_fg_observation::Kind::XEFG_PRESENT_ENTRY: {
        const auto& present = observed.xefg_present;
        event["kind"] = "xefg_present_entry";
        event["call_id"] = observed.call_id;
        event["present"] = {{"sdk_context", present.sdk_context}, {"context_identity", present.context_identity},
            {"epoch", present.epoch}, {"generation", present.generation},
            {"present_id", present.has_present_id ? Json(present.present_id) : Json(nullptr)},
            {"repeated", present.repeated}, {"proxy", resource_identity(present.proxy)},
            {"backbuffer", resource_identity(present.backbuffer)}, {"method", present.method},
            {"interval", present.interval}, {"flags", present.flags}};
        break;
      }
      case edit_fg_observation::Kind::XEFG_CONSTANTS: {
        const auto& constants = observed.xefg_constants;
        event["kind"] = "xefg_constants";
        event["call_id"] = observed.call_id;
        event["api_result"] = observed.api_result;
        event["api_return_ns"] = observed.api_return_ns;
        event["constants"] = {{"sdk_slot", constants.sdk_slot}, {"sdk_context", constants.sdk_context},
            {"context_identity", constants.context_identity}, {"epoch", constants.epoch},
            {"present_id", constants.present_id},
            {"frame_time_ms", constants.has_frame_time ? Json(constants.frame_time_ms) : Json(nullptr)}};
        break;
      }
      case edit_fg_observation::Kind::SR_QUEUE_SUBMISSION: {
        const auto& submission = observed.queue_submission;
        const auto& execution = submission.execution;
        event["kind"] = "sr_queue_submission";
        event["submission"] = {{"queue", submission.queue}, {"list", submission.list},
            {"list_id", submission.list_id}, {"generation", submission.generation},
            {"submission_index", submission.submission_index}, {"batch_index", submission.batch_index},
            {"first_submission", submission.first_submission}, {"execute_entry_ns", execution.execute_entry_ns},
            {"execute_return_ns", execution.execute_return_ns}, {"forward_calls", execution.forward_calls},
            {"signal_fence", execution.signal_fence}, {"signal_value", execution.signal_value},
            {"signal_succeeded", execution.signal_fence != 0 ? Json(execution.signal_succeeded) : Json(nullptr)}};
        break;
      }
      case edit_fg_observation::Kind::NATIVE_FG_RETURN:
      case edit_fg_observation::Kind::XEFG_TAG_RETURN:
      case edit_fg_observation::Kind::XEFG_PRESENT_RETURN:
        switch (observed.kind) {
          case edit_fg_observation::Kind::NATIVE_FG_RETURN: event["kind"] = "native_fg_return"; break;
          case edit_fg_observation::Kind::XEFG_TAG_RETURN: event["kind"] = "xefg_tag_return"; break;
          default: event["kind"] = "xefg_present_return"; break;
        }
        event["call_id"] = observed.call_id;
        event["api_result"] = observed.api_result;
        event["api_return_ns"] = observed.api_return_ns;
        if (observed.kind == edit_fg_observation::Kind::XEFG_PRESENT_RETURN) {
          const auto& status = observed.present_status;
          const bool valid = status.queried && status.api_result == 0;
          event["sdk_present_status"] = {{"queried", status.queried},
              {"api_result", status.queried ? Json(status.api_result) : Json(nullptr)},
              {"frames_presented", valid ? Json(status.frames_presented) : Json(nullptr)},
              {"frame_gen_result", valid ? Json(status.frame_gen_result) : Json(nullptr)},
              {"enabled", valid ? Json(status.enabled) : Json(nullptr)}};
        }
        break;
    }
    fg_observation_events.push_back(std::move(event));
  }
  const auto device_observation = [](const fg::xefg::BridgeDeviceObservation& observed) {
    return Json{{"object_present", observed.object_present}, {"swapchain_unwrapped", observed.swapchain_unwrapped},
        {"swapchain_result", observed.swapchain_result}, {"device11_result", observed.device11_result},
        {"device12_result", observed.device12_result}, {"returned_device_request", observed.returned_device_request},
        {"returned_device_identity", observed.returned_device_identity},
        {"device11_interface_result", observed.device11_interface_result},
        {"device12_interface_result", observed.device12_interface_result},
        {"device11_interface_identity", observed.device11_interface_identity},
        {"device12_interface_identity", observed.device12_interface_identity}};
  };
  Json edit_off_sources = Json::array();
  Json edit_device_observation = nullptr;
  Json edit_off_events = nullptr;
  if (edit_reuse_adaptive_experiment.load()) {
    const auto trace = fg::xefg::CopyBridgeEvents();
    Json events = Json::array();
    for (uint32_t index = 0; index < trace.count; ++index) {
      const auto& event = trace.events[index];
      const char* kind = "unobserved";
      switch (event.kind) {
        case fg::xefg::BridgeEventKind::ENABLE_BEGIN: kind = "enable_begin"; break;
        case fg::xefg::BridgeEventKind::ENABLE_END: kind = "enable_end"; break;
        case fg::xefg::BridgeEventKind::LINK_REVOKED: kind = "link_revoked"; break;
        case fg::xefg::BridgeEventKind::LINK_OBSERVED: kind = "link_observed"; break;
      }
      const char* method = "unobserved";
      switch (event.source_entry.method) {
        case fg::xefg::BridgePresentMethod::UNOBSERVED: break;
        case fg::xefg::BridgePresentMethod::PRESENT: method = "Present"; break;
        case fg::xefg::BridgePresentMethod::PRESENT1: method = "Present1"; break;
      }
      events.push_back({{"kind", kind}, {"sequence", event.sequence}, {"observed_ns", event.observed_ns},
          {"sdk_return_ns", event.sdk_return_ns}, {"thread_id", event.thread_id},
          {"context_identity", event.context_identity}, {"declaration", event.declaration}, {"epoch", event.epoch},
          {"link_generation", event.link_generation}, {"source_swapchain", event.source_swapchain},
          {"source_swapchain_generation", event.source_swapchain_generation},
          {"source", {{"handle", event.source.handle}, {"generation", event.source.generation},
              {"device11", event.source.device11}, {"device12", event.source.device12}}},
          {"reason", event.reason}, {"enabled_request", event.enabled_request}, {"sdk_status", event.sdk_status},
          {"off_observed", event.off_observed},
          {"source_entry", {{"method", method}, {"return_address", event.source_entry.return_address},
              {"thread_id", event.source_entry.thread_id}, {"proxy_entry_depth", event.source_entry.proxy_entry_depth},
              {"interval", event.source_entry.interval}, {"flags", event.source_entry.flags}}}});
    }
    edit_off_events = {{"last_sequence", trace.last_sequence}, {"overwritten", trace.overwritten},
        {"events", std::move(events)}};
    const auto observed = fg::xefg::QueryBridgeOff({});
    edit_device_observation = {{"query_reason", observed.reason}, {"sdk_context", observed.context},
        {"sdk_proxy", observed.proxy}, {"context_identity", observed.context_identity},
        {"context_epoch", observed.epoch}, {"init_kind", observed.init_kind},
        {"application_device11", observed.application_device11}, {"proxy_device11", observed.proxy_device11},
        {"application_device_observation", device_observation(observed.application)},
        {"proxy_device_observation", device_observation(observed.proxy_device)}};
    for (const auto& [handle, source] : create_contracts) {
      if (source.source_device12_identity == nullptr) continue;
      const auto off = EditReuseXefgOffLocked(handle);
      edit_off_sources.push_back({{"source_handle", reinterpret_cast<uintptr_t>(handle)},
          {"source_generation", source.source_generation},
          {"device12", reinterpret_cast<uintptr_t>(source.source_device12_identity.Get())},
          {"available", off.available}, {"reason", off.reason}, {"source_link_reason", off.source_link_reason},
          {"context_identity", off.context_identity}, {"context_epoch", off.epoch},
          {"sdk_context", off.context}, {"sdk_proxy", off.proxy}, {"init_kind", off.init_kind},
          {"application_device11", off.application_device11}, {"proxy_device11", off.proxy_device11},
          {"application_device_observation", device_observation(off.application)},
          {"proxy_device_observation", device_observation(off.proxy_device)},
          {"source_link_generation", off.source_link_generation}, {"uses_source_link", off.uses_source_link},
          {"source_swapchain", off.source_swapchain}, {"source_swapchain_generation", off.source_swapchain_generation},
          {"source_present_thread_id", off.source_present_thread_id},
          {"source_present_proxy_entry_depth", off.source_present_proxy_entry_depth},
          {"provider_matches", off.MatchesOutput(output)}});
    }
  }
  Json edit_sources = Json::array();
  Json caches = Json::array();
  for (const auto& [handle, feature] : features) {
    for (uint32_t pass = 0; pass < kMaxNrPasses; ++pass) {
      const auto& edit = feature.slots[pass].edit_reuse;
      if (edit == nullptr) continue;
      edit_sources.push_back({{"source_handle", reinterpret_cast<uintptr_t>(handle)},
          {"source_generation", feature.source_generation}, {"source_frame", feature.sr_sequence},
          {"source_type_confirmed", feature.source_type_confirmed},
          {"source_feature", static_cast<uint32_t>(feature.source_feature)}, {"pass", pass + 1},
          {"working_size", {edit->width, edit->height}}, {"output_size", {edit->output_width, edit->output_height}},
          {"anchor_generation", edit->anchor_generation}, {"source_sequence", edit->source_sequence},
          {"reuse_count", edit->reuse_count}, {"valid", edit->valid}, {"reused", edit->reused},
          {"evidence", "recorded_edit_cache_state_not_gpu_completion"}});
    }
    const auto& cache = feature.adaptive_cache;
    if (cache == nullptr) continue;
    Json slots = Json::array();
    for (size_t index = 0; index < cache->count; ++index) {
      const auto& tier = cache->tiers[index];
      const auto& current = (index == cache->active ? feature : tier.state);
      Json models = Json::array();
      for (uint32_t pass = 0; pass < kMaxNrPasses; ++pass) {
        const auto& model = current.slots[pass];
        if (model.handle == nullptr) continue;
        models.push_back({{"pass", pass + 1}, {"handle", reinterpret_cast<uintptr_t>(model.handle)},
            {"parameters", reinterpret_cast<uintptr_t>(model.parameters)},
            {"create_input", {model.create_input_width, model.create_input_height}},
            {"create_output", {model.create_output_width, model.create_output_height}}});
      }
      slots.push_back({{"slot", index}, {"active", index == cache->active}, {"ready", tier.ready},
          {"logical_size", {current.input_width, current.input_height}}, {"models", std::move(models)}});
    }
    Json sampling = nullptr;
    if (feature.adaptive_session != nullptr) {
      const auto& session = *feature.adaptive_session;
      double median = 0., mad = 0.;
      const bool statistics_valid = session.GpuStatistics(now, &median, &mad);
      sampling = {{"paired_sampling", session.paired_sampling}, {"sampling_generation", session.sampling_generation},
          {"gpu_count", session.gpu_count},
          {"latest_recorded_ns", session.gpu_count != 0 ? Json(session.gpu_recorded_ns[session.gpu_count - 1]) : Json(nullptr)},
          {"statistics_valid", statistics_valid}, {"median_us", statistics_valid ? Json(median) : Json(nullptr)},
          {"mad_us", statistics_valid ? Json(mad) : Json(nullptr)}, {"evidence", "controller_per_source_gpu_chain"}};
    }
    caches.push_back({{"source_handle", reinterpret_cast<uintptr_t>(handle)}, {"physical_slot_count", cache->count},
        {"active_slot", cache->active}, {"source_frame", feature.sr_sequence},
        {"trial", feature.adaptive_session != nullptr ? Json(feature.adaptive_session->trial) : Json(nullptr)},
        {"sampling", std::move(sampling)}, {"slots", std::move(slots)}});
  }
  if (identity != Identity()) {
    state["reason"] = "configuration_changed";
    return state;
  }
  state.update({{"available", true}, {"reason", "observed"}, {"sampled_ns", now}, {"identity", identity},
      {"settings", std::move(settings)}, {"configuration_generation", identity["configuration_generation"]},
      {"config_epoch", identity["config_epoch"]}, {"presents", presents_observed.load()},
      {"successful_source_frames", SourceSuccessfulEvaluations()},
      {"nr_features_created", nr_features_created},
      {"edit_reuse", {{"requested", edit_reuse_enabled.load()}, {"refreshes", edit_reuse_refreshes.load()},
          {"reuses", edit_reuse_reuses.load()}, {"fallbacks", edit_reuse_fallbacks.load()},
          {"sources", std::move(edit_sources)},
          {"fg_environment", {{"available", fg_environment.available}, {"reason", fg_environment.reason},
              {"provider", fg_environment.provider}, {"context", fg_environment.context},
              {"generation", fg_environment.generation},
              {"evidence", "fg_environment_metadata_not_source_handoff"}}},
          {"fg_observation", {{"enabled", fg_observed.enabled}, {"state", fg_observation_state},
              {"reason", fg_observed.stop_reason}, {"request_generation", fg_observed.request_generation},
              {"source_frames", fg_observed.source_frames}, {"event_count", fg_observed.count},
              {"overflow", fg_observed.overflow},
              {"source_copyback_observed", fg_observed.source_copyback_observed},
              {"source", source_observation(fg_observed.source)}, {"events", std::move(fg_observation_events)},
              {"evidence", "cpu_call_and_recording_observations_not_gpu_completion_or_pixel_handoff"},
              {"resource_identity_scope", "IUnknown_after_known_ReShade_unwrap;Streamline_faces_remain_distinct"},
              {"first_source_prefix_complete", false}}},
          {"xefg_off_sources", std::move(edit_off_sources)},
          {"xefg_device_observation", std::move(edit_device_observation)},
          {"xefg_off_events", std::move(edit_off_events)},
          {"evidence", "process_counters_not_activation_or_gpu_completion"}}},
      {"experiments", {{"adaptive_feature_mode", identity["experiments"]["adaptive_feature_mode"]},
          {"bridge_adaptive_experiment", identity["experiments"]["bridge_adaptive_experiment"]},
          {"bridge_adaptive_evidence", "requested_enabled_not_activation"},
          {"edit_reuse_adaptive_experiment", identity["experiments"]["edit_reuse_adaptive_experiment"]},
          {"edit_reuse_adaptive_evidence", identity["experiments"]["edit_reuse_adaptive_evidence"]},
          {"edit_reuse_fg_experiment", identity["experiments"]["edit_reuse_fg_experiment"]},
          {"edit_reuse_fg_evidence", "requested_enabled_not_activation"},
          {"evidence", "requested_mode_not_activation"}}},
      {"adaptive_caches", std::move(caches)},
      {"nvidia_vfg", std::move(nvidia_vfg)},
      {"independent_fg", std::move(independent_fg)},
      {"streamline", std::move(streamline)},
      {"output_framerate", {{"available", output.available}, {"reason", output_framerate::ReasonText(output.reason)},
          {"source", output_framerate::SourceText(output.source)}, {"source_generation", output.source_generation},
          {"identity", output.identity}, {"fg_off", output.fg_off},
          {"configuration_generation", output.configuration_generation}, {"window_serial", output.window_serial},
          {"window_begin_ns", output.window_begin_ns}, {"window_end_ns", output.window_end_ns},
          {"fps", output.available ? Json(output.fps) : Json(nullptr)},
          {"fps_mad", output.available ? Json(output.fps_mad) : Json(nullptr)},
          {"requested_multiplier", output.requested_multiplier != 0 ? Json(output.requested_multiplier) : Json(nullptr)},
          {"sdk_group_multiplier", output.sdk_group_multiplier != 0 ? Json(output.sdk_group_multiplier) : Json(nullptr)},
          {"native_fsr_multiplier", output.native_fsr_multiplier != 0 ? Json(output.native_fsr_multiplier) : Json(nullptr)},
          {"native_fsr30", output.native_fsr30}, {"native_fsr_submitted", output.native_fsr_submitted},
          {"observed_multiplier", output.available && output.observed_multiplier > 0. ? Json(output.observed_multiplier) : Json(nullptr)}}},
      {"disabled_resources_released", disabled_resources_released.load()}, {"overlay_open", hud_overlay_open.load()},
      {"plan", {{"valid", plan.valid}, {"reason", stage_plan::ReasonText(plan.reason)}, {"passes", std::move(passes)}}},
      {"stages", std::move(stages)}, {"resolved_masks", std::move(masks)},
      {"adaptive", {{"reason", adaptive_resolution::ReasonText(adaptive.reason)}, {"generation", adaptive.generation},
          {"coefficient", adaptive.coefficient}, {"ready_levels", adaptive.ready_levels},
          {"prepared_levels", adaptive.prepared_levels}, {"upper", sizes["upper"]},
          {"requested", sizes["requested"]}, {"applied", sizes["applied"]},
          {"output_fps", output.available && adaptive.output_fps > 0. ? Json(adaptive.output_fps) : Json(nullptr)},
          {"gpu_ms", adaptive.gpu_ms > 0. ? Json(adaptive.gpu_ms) : Json(nullptr)},
          {"measurement_scope", "last_controller_observation"},
          {"preparation_cpu_ms", adaptive.preparation_cpu_ms},
          {"preparation_vram_delta_bytes", adaptive.preparation_vram_delta_bytes},
          {"peak_process_vram_bytes", adaptive.peak_process_vram_bytes}}}});
  if (!native_evaluate.is_null()) {
    state["edit_reuse"]["native_evaluate"] = std::move(native_evaluate);
  }
  if (include_spatial && stage_source_api.load(std::memory_order_relaxed) == capability::Api::VULKAN) {
    // The Vulkan query pool is tied to its native recording and submission,
    // not to the DXGI timer rings. Poll never waits for a live recording.
    auto& monitor = vk::spatial_monitor;
    monitor.Poll(now);
    const auto& sample = monitor.completed;
    const auto& pass = sample.passes[0];
    const bool current = FreshGpuSample(sample, now)
        && sample.identity.configuration_generation == configuration
        && sample.identity.source_generation == vk::configuration_facts.source_generation
        && sample.identity.device_session == gpu_timers::device_session;
    const auto& proof = monitor.recording;
    auto groups = Json::array();
    for (uint32_t index = 0; index < vk::dev_group_samples.size(); ++index) {
      const auto& group = vk::dev_group_samples[index];
      auto grids = Json::array();
      for (uint32_t pass = 0; pass < group.count; ++pass) {
        grids.push_back({{"pass", group.begin + pass + 1}, {"size", {group.grids[pass].width, group.grids[pass].height}}});
      }
      groups.push_back({{"stage", stage_plan::Name(static_cast<stage_plan::Stage>(index))},
          {"recorded_groups", group.groups}, {"model_evaluates", group.model_evaluates},
          {"configuration", group.configuration}, {"source_generation", group.source_generation},
          {"source_sequence", group.source_sequence}, {"recorded_ns", group.recorded_ns},
          {"motion", scene_feed::Name(group.inputs.motion)}, {"depth", scene_feed::Name(group.inputs.depth)},
          {"reference_size", {group.width, group.height}}, {"grids", grids}});
    }
    const auto& mixed = vk::dev_mixed_association;
    state["vulkan_mixed_association"] = {{"attempts", mixed.attempts.load()}, {"owners", mixed.owners.load()},
        {"acquire_misses", mixed.acquire_misses.load()}, {"records", mixed.records.load()},
        {"completed_prefixes", mixed.completed_prefixes.load()}, {"queries", mixed.queries.load()},
        {"exact", mixed.exact.load()}, {"unique", mixed.unique.load()}, {"competing", mixed.competing.load()},
        {"incomplete", mixed.incomplete.load()}, {"overwritten", mixed.overwritten.load()}};
    state["vulkan_stage_execution"] = {{"groups", groups}, {"native_sr_consumed", vk::dev_render_consumed},
        {"attachment_depth", VulkanAttachmentDepth(configuration)},
        {"present_write_submitted", vk::dev_present_submitted.load(std::memory_order_relaxed)},
        {"evidence", "recorded_group_and_accepted_downstream_events_not_physical_display"}};
    state["vulkan_nr_gpu"] = {
        {"pool_attempted", monitor.attempted}, {"pool_available", monitor.pool != VK_NULL_HANDLE},
        {"recording_pending", proof != nullptr}, {"recording_submitted", proof != nullptr && proof->latest.load() != 0},
        {"recording_retired", proof != nullptr && proof->recording_ended.load()},
        {"recording_has_timestamps", monitor.pending.samples != 0},
        {"immediate_sample", monitor.immediate_list != nullptr}, {"immediate_left", monitor.immediate_left},
        {"immediate_retirements", monitor.immediate_retirements},
        {"completion", {{"current", current}, {"recorded_ns", current ? Json(sample.recorded_ns) : Json(nullptr)},
            {"source_generation", current ? Json(sample.identity.source_generation) : Json(nullptr)},
            {"path", current ? Json(sample.path) : Json(nullptr)},
            {"output_size", current ? Json::array({sample.width, sample.height}) : Json(nullptr)},
            {"model_size", current ? Json::array({pass.width, pass.height}) : Json(nullptr)},
            {"model_request", current ? Json(pass.model) : Json(nullptr)},
            {"total_us", current && sample.total_us != 0 ? Json(sample.total_us) : Json(nullptr)},
            {"eval_us", current && sample.total_us != 0 ? Json(sample.eval_us) : Json(nullptr)}}}};
  }
#if defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
  const auto probe = fg_output_probe::CopySnapshot();
  const auto& native_probe = probe.native;
  Json xefg_probes = Json::array();
  for (const auto& context : probe.xefg) {
    if (!context.observed) continue;
    xefg_probes.push_back({{"sequence", context.observed_sequence}, {"registered", context.registered},
        {"stopped", context.stopped}, {"reason", context.reason}, {"sdk_slot", context.sdk_slot},
        {"module_base", context.module_base}, {"sdk_context", context.sdk_context},
        {"context_identity", context.context_identity}, {"init_epoch", context.init_epoch},
        {"init_generation", context.init_generation}, {"current_epoch", context.current_epoch},
        {"current_generation", context.current_generation}, {"debug_export", context.debug_export},
        {"init_result", context.init_result_available ? Json(context.init_result) : Json(nullptr)},
        {"show_result", context.show_called ? Json(context.show_result) : Json(nullptr)},
        {"tag_result", context.tag_called ? Json(context.tag_result) : Json(nullptr)},
        {"debug_applied", context.debug_applied},
        {"active", context.registered && !context.stopped && context.debug_applied
            && fg_environment.available && fg_environment.provider == 2
            && fg_environment.context == context.context_identity},
        {"destroy_result", context.destroy_called ? Json(context.destroy_result) : Json(nullptr)}});
  }
  const auto& marker = fg_output_marker_window;
  state["edit_reuse"]["fg_observation"]["serialized_event_limit"] = 16;
  state["edit_reuse"]["fg_output_probe"] = {
      {"dedicated_validation_build", true}, {"evidence", "sdk_display_configuration_and_marker_recording_not_output_pixels"},
      {"sequence", probe.sequence}, {"overflow", probe.overflow}, {"xefg", std::move(xefg_probes)},
      {"native", {{"observed", native_probe.observed}, {"active", native_probe.active},
          {"sequence", native_probe.observed_sequence}, {"success_generation", native_probe.after_success_generation},
          {"reason", native_probe.reason}, {"stopped", native_probe.stopped},
          {"version_supported", native_probe.version_supported},
          {"viewport", native_probe.observed ? Json(native_probe.viewport) : Json(nullptr)},
          {"struct_version", native_probe.observed ? Json(native_probe.struct_version) : Json(nullptr)},
          {"mode", native_probe.version_supported ? Json(native_probe.mode) : Json(nullptr)},
          {"num_frames", native_probe.version_supported ? Json(native_probe.num_frames) : Json(nullptr)},
          {"original_flags", native_probe.version_supported ? Json(native_probe.original_flags) : Json(nullptr)},
          {"forwarded_flags", native_probe.version_supported ? Json(native_probe.forwarded_flags) : Json(nullptr)},
          {"flag_forwarded", native_probe.flag_forwarded},
          {"api_result", native_probe.observed ? Json(native_probe.result) : Json(nullptr)}}},
      {"marker", {{"request_generation", marker.request_generation}, {"enabled", marker.enabled},
          {"bound", marker.bound}, {"stopped", marker.stopped}, {"reason", marker.reason},
          {"frame_limit", marker.MAX_FRAMES}, {"recorded", marker.recorded},
          {"refreshes", marker.refreshes}, {"reuses", marker.reuses},
          {"first_sequence", marker.first_sequence}, {"last_sequence", marker.last_sequence},
          {"last_recorded_ns", marker.last_recorded_ns}, {"source", marker.binding.source},
          {"source_generation", marker.binding.source_generation}, {"provider", marker.binding.provider},
          {"context", marker.binding.context}, {"environment_generation", marker.binding.environment_generation},
          {"roi_position", "source_width/4,source_height/3"}, {"roi_size", {128, 64}},
          {"encoding", "scRGB_FP16_or_PQ_RGB10A2_after_commit_alpha_preserved"}}}};
#endif
  return state;
}

// The pipe worker formats the bounded snapshot after releasing the registry.
inline Json SrChangesDx11(const sr::internal::ChangesDx11& history) {
  const auto describe = [](const sr::internal::KeyDx11& key) {
    return Json{{"width", key.width}, {"height", key.height}, {"output_width", key.output_width},
                {"output_height", key.output_height}, {"game_mode", static_cast<uint32_t>(key.game_mode)},
                {"hdr", key.hdr}, {"auto_exposure", key.auto_exposure}, {"motion_low_res", key.motion_low_res},
                {"motion_jittered", key.motion_jittered}, {"depth_inverted", key.depth_inverted},
                {"enabled", key.settings.enabled}, {"preset", key.settings.preset}};
  };
  const auto input = [](sr::RenderExtent render, const sr::internal::KeyDx11& key) {
    return Json{{"width", render.width}, {"height", render.height},
                {"inferred_quality", sr::QualityFromDimensions(render.width, render.height,
                                                               key.output_width, key.output_height)}};
  };
  Json events = Json::array();
  const auto first = history.count > history.events.size() ? history.count - history.events.size() : 0;
  for (auto i = first; i < history.count; ++i) {
    const auto& event = history.events[i % history.events.size()];
    const auto* source = event.source == sr::Source::TEMPORAL ? "temporal" : event.source == sr::Source::FFX ? "ffx"
        : event.source == sr::Source::XESS ? "xess" : "native";
    Json item{{"serial", event.serial}, {"observed_ns", event.observed_ns}, {"reason", event.reason}, {"source", source},
              {"lifetime", event.lifetime}, {"old_token", event.old_token}, {"token", event.token},
              {"requested", {{"enabled", event.requested.enabled}, {"preset", event.requested.preset},
                             {"mode", event.mode_request}}},
              {"key", describe(event.key)}, {"input", input(event.render, event.key)}};
    if (event.previous.output_width) {
      item["previous_key"] = describe(event.previous);
      item["previous_input"] = input(event.previous_render, event.previous);
      item["changed"] = Json::array();
      for (const auto& [name, value] : item.at("previous_key").items()) {
        if (value != item.at("key").at(name)) item.at("changed").push_back(name);
      }
    }
    if (event.create_ns) item["create_ns"] = event.create_ns;
    if (event.retry_after_ns) item["retry_after_ns"] = event.retry_after_ns;
    if (event.result) item["sdk_result"] = event.result;
    events.push_back(std::move(item));
  }
  return {{"count", history.count}, {"events", std::move(events)}};
}

struct NativeSrSnapshot12 {
  struct Window {
    uint64_t generation = 0, sequence = 0, token = 0, rr_generation = 0;
    int64_t begin_ns = 0, present_ns = 0, returned_ns = 0;
    bool owner = false, exact = false, current = false, fresh = false, upstream = false;
    SrOutputStatus display;
    PresentStream::PresentWork work;
    bool depth_owner = false;
    uint8_t depth_pause = 0, depth_misses = 0;
    NativeOutput12 confirmed;
  };
  NativeSrTrace12 native;
  std::array<Window, 4> windows{};
  size_t count = 0;
  int64_t sampled_ns = 0;

  // Called under the stage snapshot's runtime lock. No COM objects, command
  // lists or UI runtime references cross into the worker's response.
  void ReadLocked() {
    native = native_sr_trace12;
    sampled_ns = SteadyNowNs();
    if (!d3d12_device_seen.load(std::memory_order_relaxed)) return;
    for (const auto& [_, stream] : present_streams) {
      const auto& activity = stream.present_sr_activity;
      const auto route = stream.application_output;
      if (!route || activity.d3d11) continue;
      const auto physical = output_framerate::FindPresentColorOwnerForRoute(route);
      const auto& observation = activity.observation;
      windows[count++] = {.generation = route.generation, .sequence = stream.application_sequence,
          .token = observation.native_token12, .rr_generation = observation.rr_generation12,
          .begin_ns = stream.standalone_source_begin_ns,
          .present_ns = stream.application_time_ns, .returned_ns = observation.returned_ns,
          .owner = physical && physical == observation.owner, .exact = observation.exact_output,
          .current = CurrentSrActivity(stream, activity, physical, false, configuration_generation.load()),
          .fresh = stream.application_time_ns > 0 && sampled_ns >= stream.application_time_ns
              && sampled_ns - stream.application_time_ns <= scene_feed::MAX_AGE_NS,
          .upstream = stream.present_sr == PresentSrChoice::GAME_SR,
          .display = DescribeSrOutput(scene_feed::Read(route), sampled_ns, &stream, nullptr),
          .work = stream.present_work,
          .depth_owner = static_cast<bool>(stream.ordinary_depth_owner),
          .depth_pause = stream.ordinary_depth_pause, .depth_misses = stream.ordinary_depth_misses};
      if (const auto* confirmed = LastConfirmedNativeOutput12(stream, sampled_ns)) windows[count - 1].confirmed = *confirmed;
      if (count == windows.size()) break;
    }
  }

  Json Report() const {
    Json active = Json::array();
    for (size_t i = 0; i < count; ++i) {
      const auto& item = windows[i];
      const auto& status = item.display;
      active.push_back({{"generation", item.generation}, {"sequence", item.sequence}, {"native_token", item.token},
          {"rr_generation", item.rr_generation}, {"begin_ns", item.begin_ns}, {"present_ns", item.present_ns}, {"returned_ns", item.returned_ns},
          {"owner_match", item.owner}, {"exact", item.exact}, {"current", item.current},
          {"fresh", item.fresh}, {"game_sr", item.upstream},
          {"path", status.path ? status.path : ""}, {"detail", status.detail ? status.detail : ""},
          {"last_call", status.last_call}, {"control_token", status.sr_token},
          {"render", {status.size.render_width, status.size.render_height}},
          {"output", {status.size.output_width, status.size.output_height}}});
      const auto& work = item.work;
      active.back()["present_work"] = {
          {"sdk_physical", work.sdk_physical}, {"sdk_base", work.sdk_base}, {"selected", work.selected},
          {"guides", work.guides}, {"written", work.written}, {"accepted", work.accepted}};
      const auto& reader = work.nr_reader;
      auto& decision = active.back()["present_work"]["nr_reader"];
      if (reader.reason) {
        decision = {{"sequence", reader.sequence}, {"same_sequence", reader.sequence == item.sequence},
                    {"reason", reader.reason}, {"candidate", reader.candidate}, {"sr_sequence", reader.sr_sequence},
                    {"in_window", reader.in_window}, {"single_sr", reader.single_sr}, {"reader", reader.reader},
                    {"forwarded", reader.forwarded}, {"same_queue", reader.same_queue}, {"game_waited", reader.game_waited},
                    {"writes", reader.writes}, {"submitted_writes", reader.submitted_writes},
                    {"sdk_frame", reader.sdk_frame}, {"ordered_capture", reader.ordered_capture},
                    {"ordered_scene", reader.ordered_scene}, {"sdk_snapshot", reader.sdk_snapshot},
                    {"single_view_submit", reader.single_view_submit},
                    {"selected", reader.selected}, {"picked", reader.picked}};
      }
      const auto& audit = work.depth;
      auto& depth = active.back()["ordinary_depth"];
      depth = {{"attempts", audit.attempts}, {"admitted", audit.admitted}, {"active", audit.active},
               {"armed", audit.armed}, {"confirmed", audit.confirmed}, {"owner", item.depth_owner},
               {"pause", item.depth_pause}, {"misses", item.depth_misses}, {"last_unarmed", nullptr}};
      const auto impact = [](const auto& reason) -> Json {
        return {{"indirect", reason.indirect ? Json(reason.indirect) : Json(nullptr)},
                {"foreign_unproven", reason.foreign_unproven}};
      };
      const auto& armed = audit.last_armed;
      if (armed.frame.sequence) {
        depth["last_armed"] = {{"epoch", armed.frame.epoch}, {"sequence", armed.frame.sequence},
            {"rtvs", armed.rtvs}, {"unmatched_size", armed.unmatched_size}, {"paired_clears", armed.paired_clears},
            {"draws", armed.draws}, {"qualified", armed.qualified},
            {"first_draw_reject", armed.first_draw_reject ? armed.first_draw_reject : ""},
            {"closed", armed.closed}, {"invalid", armed.invalid}, {"transitioned", armed.transitioned},
            {"direct", armed.direct}, {"copied", armed.copied}, {"producer", armed.producer},
            {"submitted", armed.submitted}, {"after_submit", armed.after_submit}, {"foreign", armed.foreign},
            {"invalid_window", armed.invalid_window}, {"seal", armed.seal}, {"registered", armed.registered},
            {"forwarded", armed.forwarded}, {"confirmed", armed.confirmed}};
        auto& result = depth["last_armed"];
        result["impact"] = impact(armed.impact);
        result["borrowed"] = armed.borrowed;
        result["tail"] = {{"draws", armed.tail_draws}, {"directions", armed.tail_directions},
                          {"written", armed.tail_written}, {"foreign_depth", armed.foreign_depth}};
        if (armed.tail_state) result["tail"]["state"] = static_cast<uint32_t>(*armed.tail_state);
        if (armed.impact.indirect) result["same_surface"] = armed.same_surface;
        const auto& submitted = armed.queue;
        const auto& events = submitted.events;
        result["queue"] = {{"lists", submitted.lists}, {"unobserved", submitted.unobserved},
            {"last_lists", submitted.last_lists}, {"clears", events.clears}, {"draws", events.draws},
            {"color", events.color}, {"backbuffer", events.backbuffer}, {"transitions", events.transitions}};
        if (events.clears) result["queue"]["last_clear"] = events.last_clear;
        if (events.transitions) {
          result["queue"]["last_after"] = events.last_after;
          result["queue"]["last_flags"] = events.last_flags;
        }
      }
      if (audit.last_unarmed_sequence) {
        depth["last_unarmed"] = {{"sequence", audit.last_unarmed_sequence}, {"epoch", audit.last_unarmed_epoch},
                                 {"status", audit.status}, {"surfaces", audit.surfaces}, {"matched", audit.matched},
                                 {"selected", audit.selected}, {"hooks", audit.hooks}};
        const auto& lists = audit.native_lists;
        depth["last_unarmed"]["impact"] = impact(lists.impact);
        depth["last_unarmed"]["submission"] = {
            {"first_failure", lists.first_failure ? lists.first_failure : ""},
            {"host_flush", audit.host_flush}, {"dxgi_calls", audit.dxgi_calls}, {"ignored_dxgi", lists.ignored_dxgi},
            {"known", lists.known}, {"unmapped", lists.unmapped}, {"open", lists.open}, {"wrong_device", lists.wrong_device},
            {"incomplete", lists.incomplete}, {"unordered", lists.unordered}, {"depth_draws", lists.draws},
            {"list_budget", audit.list_budget}, {"surface_budget", audit.surface_budget}};
        const auto site = [](const auto& observed) -> Json {
          if (!observed.call) return nullptr;
          return {{"call", observed.call}, {"count", observed.count}, {"dxgi", observed.dxgi},
                  {"same_thread", observed.same_thread}, {"pending", observed.pending},
                  {"single", observed.single}, {"host", observed.host}};
        };
        auto& submission = depth["last_unarmed"]["submission"];
        submission["first_unmapped"] = site(lists.first_unmapped);
        if (lists.first_unmapped.call) submission["first_unmapped"]["index"] = lists.first_unmapped.index;
        submission["turn_end"] = site(lists.turn_end);
        if (lists.turn_end.call) submission["turn_end"]["neutral"] = lists.turn_end.neutral;
        if (lists.views[0].layout.width) {
          auto& views = depth["last_unarmed"]["depth_views"];
          views["scope"] = audit.matched ? "matched" : "observed";
          for (const auto& sample : lists.views) {
            const auto& layout = sample.layout;
            if (!layout.width) continue;
            const auto& vp = sample.viewport;
            Json view{{"format", layout.format}, {"resource_format", layout.resource_format},
                      {"allocation", {layout.width, layout.height}}, {"viewport", {vp.x, vp.y, vp.width, vp.height}}};
            if (sample.states) view["draw_states"] = sample.states;
            views["samples"].push_back(std::move(view));
          }
          if (audit.matched == 2) views["same_resource"] = lists.same_resource;
        }
      }
      const auto& link = item.confirmed;
      const auto& observed = link.observation;
      if (link.sequence) {
        active.back()["last_confirmed"] = {
            {"sequence", link.sequence}, {"returned_ns", observed.returned_ns},
            {"proof", link.proof == NativeOutputProof12::OUTPUT ? "output"
                : link.proof == NativeOutputProof12::FRAME_TAG ? "frame_tag"
                : link.proof == NativeOutputProof12::FRAME_GENERATION ? "fg_view" : "present_start"},
            {"native_token", observed.sr_token}, {"rr_generation", observed.rr_generation},
            {"render", {observed.size.render_width, observed.size.render_height}},
            {"output", {observed.size.output_width, observed.size.output_height}},
            {"size_valid", observed.size.Valid()}};
      }
    }
    const auto& view = fg::native_options::internal::view_diagnostics;
    const auto marker = fg::native_options::frame_source::Snapshot();
    return {{"sampled_ns", sampled_ns}, {"windows", std::move(active)},
        {"links", {{"candidates", native.link_candidates}, {"queued", native.link_queued},
                   {"unmatched", native.link_unmatched}, {"no_scope", native.link_no_scope},
                   {"no_output", native.link_no_output}, {"status_changed", native.link_status_changed},
                   {"outer_failed", native.link_outer_failed}, {"conflicts", native.link_conflicts},
                   {"expired", native.link_expired}, {"no_view", native.link_no_view},
                   {"no_frame", native.link_no_frame}, {"wrong_frame", native.link_wrong_frame},
                   {"output", native.link_direct}, {"frame_tag", native.link_tag},
                   {"marker_available", native.link_marker_seen}, {"marker_same_frame", native.link_marker_same},
                   {"present_start", native.link_marker},
                   {"missing_viewport", native.link_no_viewport}, {"zero_binding", native.link_zero},
                   {"unbound_view", native.link_unbound}, {"other_owner", native.link_other_owner},
                   {"binding_changed", native.link_rebound}, {"preserved", native.link_preserved},
                   {"fg_view", native.link_fg}, {"late", native.link_late}, {"receipt_mismatch", native.link_stale_view},
                   {"sdk", {{"hooks", fg::native_options::FrameHookFacts()}, {"calls", view.sdk.load()},
                            {"registered", view.registered.load()}, {"backbuffer", view.buffer.load()},
                            {"owner_bb", view.owner_bb.load()}, {"unbound", view.unbound.load()},
                            {"invalid", view.invalid.load()}, {"changed", view.changed.load()},
                            {"unbound_marker_bb", view.unbound_marker_bb.load()},
                            {"binding", view.binding.load()}, {"marker", view.marker.load()},
                            {"tag", view.tag.load()}, {"conflict", view.conflict.load()},
                            {"marker_epoch", marker.marker_epoch}, {"marker_reason", marker.marker_reason ? marker.marker_reason : ""}}},
                   {"tags", {{"backbuffer", view.bb.load()}, {"extent_only", view.extent.load()},
                             {"clear", view.clear.load()}, {"unregistered", view.unregistered.load()},
                             {"bound", view.bound.load()}, {"framed", view.framed.load()},
                             {"scaling", view.scaling.load()}, {"scaling_framed", view.scaling_framed.load()},
                             {"scaling_valid", view.scaling_valid.load()}, {"scaling_owner", view.scaling_owner.load()},
                             {"hudless", view.hudless.load()}, {"hudless_framed", view.hudless_framed.load()},
                             {"hudless_valid", view.hudless_valid.load()}, {"hudless_owner", view.hudless_owner.load()}}},
                   {"fg", {{"ngx", view.ngx_fg.load()}, {"ngx_bb", view.ngx_bb.load()},
                           {"ngx_input", view.ngx_input.load()}, {"ngx_owner", view.ngx_owner.load()},
                           {"ngx_ok", view.ngx_ok.load()}, {"ngx_replaced", view.ngx_replaced.load()},
                           {"ngx_receipt", view.ngx_receipt.load()}, {"ngx_known", view.ngx_known.load()},
                           {"ngx_zero", view.ngx_zero.load()}, {"ngx_original_bb", view.ngx_original_bb.load()},
                           {"public", view.fg.load()}, {"viewport", view.fg_view.load()},
                           {"inner", view.fg_inner.load()}, {"direct", view.fg_direct.load()},
                           {"published", view.fg_published.load()}}}}},
        {"sl", {{"sr_rr_calls", intercepted_streamline_dlss_evaluations.load()},
                {"rr_ok", sl_rr_ok.load()}, {"rr_failed", sl_rr_failed.load()}, {"rr_inner_seen", sl_rr_inner.load()},
                {"tag_calls", intercepted_streamline_tag_calls.load()}, {"sr_ok", sl_sr_ok.load()},
                {"viewport", sl_sr_viewport.load()}, {"inner_seen", sl_sr_inner.load()},
                {"framed_match", sl_sr_framed_match.load()}, {"legacy_match", sl_sr_legacy_match.load()},
                {"public_veto_attempts", sl_sr_public_veto.load()}}},
        {"ngx", {{"successes", native.successes}, {"failures", native.failures}, {"no_token", native.no_token},
                 {"rr_successes", native.rr_successes}, {"last_token", native.last_token},
                 {"last_success_ns", native.last_success_ns}}},
        {"rr", {{"generation", native.rr_generation}, {"last_success_ns", native.rr_last_ns},
                {"failures", native.rr_failures}, {"routed", native.rr_routed},
                {"exact", native.rr_exact}, {"device_only", native.rr_device_only}, {"size_valid", native.rr_size.Valid()},
                {"render", {native.rr_size.render_width, native.rr_size.render_height}},
                {"declared_output", {native.rr_size.output_width, native.rr_size.output_height}}}},
        {"route", {{"routed", native.routed}, {"missing_device", native.missing_device},
                   {"missing_color", native.missing_color}, {"ambiguous", native.ambiguous},
                   {"backbuffer", native.backbuffer}, {"local_pair", native.local_pair},
                   {"source_map", native.source_map}, {"device_only", native.device_only}}}};
  }
};

// Only the control pipe worker calls this command. It owns the path and
// writes CPU copies. Immediate-context work stays in the DX11 callbacks.
inline Json SceneCapture(const Json& request) {
  namespace capture = scene_feed::dx11;
  static std::filesystem::path directory;
  const auto id = request.value("id", std::string{});
  if (id.empty() || id.size() > 96 || !std::ranges::all_of(id, [](unsigned char ch) {
        return std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.';
      })) return {{"ok", false}, {"reason", "invalid_request_id"}};
  const auto action = request.value("action", Json(nullptr));
  bool accepted = false;
  Json result;
  constexpr std::array<std::string_view, 3> comparisons{"auto", "estimated", "native"};
  if (action == "census_arm" || action == "census_status" || action == "census_cancel") {
    static std::filesystem::path census_directory;
    if (action == "census_arm") {
      if (!scene_feed::Enabled()) return {{"ok", false}, {"reason", "scene_feed_disabled"}};
      const auto path = request.find("output_directory");
      const auto frames = request.value("frames", Json(3u));
      if (path != request.end() && path->is_string() && frames.is_number_unsigned() && frames <= 48u
          && !scene_capture_active.load(std::memory_order_acquire)) {
        const auto& utf8 = path->get_ref<const std::string&>();
        std::filesystem::path resolved;
        std::error_code ec;
        if (screenshot::ResolveCaptureParent(std::filesystem::path(std::u8string(utf8.begin(), utf8.end())), &resolved)
            && std::filesystem::is_empty(resolved, ec) && !ec && dev_census::Arm(frames.get<uint32_t>())) {
          census_directory = std::move(resolved);
          accepted = true;
        }
      }
    } else if (action == "census_cancel") {
      dev_census::Cancel();
      census_directory.clear();
      accepted = true;
    } else {
      std::filesystem::path resolved;
      accepted = census_directory.empty() || (screenshot::ResolveCaptureParent(census_directory, &resolved)
          && resolved == census_directory && dev_census::Save(census_directory));
    }
    result = dev_census::Status();
  } else if (action == "layer_pixels" || action == "layer_cancel") {
    namespace timing = temporal_backend::xefg_stage_timing;
    uint32_t origin = timing::NO_LAYER_REQUEST;
    if (action == "layer_pixels") {
      const auto left = request.value("left", Json(nullptr));
      const auto top = request.value("top", Json(nullptr));
      constexpr auto limit = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION - timing::LAYER_SIDE;
      if (!left.is_number_unsigned() || left > limit || !top.is_number_unsigned() || top > limit) {
        return {{"ok", false}, {"reason", "invalid_layer_region"}};
      }
      origin = left.get<uint32_t>() | (top.get<uint32_t>() << 16);
    }
    timing::requested_layer_pixel.store(origin, std::memory_order_relaxed);
    timing::requested_candidate_pixel.store(origin, std::memory_order_relaxed);
    result["armed"] = origin != timing::NO_LAYER_REQUEST;
    accepted = true;
  } else if (action == "compare") {
    const auto source = request.find("source");
    if (source == request.end() || !source->is_string()) return {{"ok", false}, {"reason", "invalid_comparison"}};
    const auto match = std::ranges::find(comparisons, source->get_ref<const std::string&>());
    if (match == comparisons.end()) return {{"ok", false}, {"reason", "invalid_comparison"}};
    scene_motion_comparison.store(static_cast<uint32_t>(match - comparisons.begin()), std::memory_order_release);
    result["comparison"] = *match;
    accepted = true;
  } else if (action == "read") {
    decltype(scene_feed::diagnostics.outputs) outputs{};
    const auto read_outputs = [&] {
      const std::shared_lock lock(scene_feed::diagnostics.mutex);
      outputs = scene_feed::diagnostics.outputs;
    };
    result = {{"outputs", Json::array()}, {"schema", "scene-feed/1"}, {"version", kAddonVersion},
              {"comparison", comparisons.at(scene_motion_comparison.load(std::memory_order_acquire))},
              {"discovery_generation", scene_feed::Generation()},
              {"fg_input", {{"request", static_cast<uint32_t>(fg::input::route.Requested())},
                            {"selected", static_cast<uint32_t>(fg::input::route.Adopted())}}}};
    // A rule looked up by this process is not proof of use on this frame.
    // Serialize only on the DEV pipe worker, separately from output receipts.
    const auto rules = scene_feed::database::SharedSnapshot();
    auto& database = result["database"];
    database = {{"ready", scene_feed::database::Ready()}, {"game_id", rules->game_id},
                {"api", rules->api}, {"route", rules->route}, {"data_version", rules->data_version},
                {"pending_version", rules->pending_version}, {"save_error", rules->save_error},
                {"update_failed", rules->update_failed}, {"fields", Json::array()}};
    for (const auto& field : rules->fields) {
      database["fields"].push_back({{"field", field.field}, {"method", field.method},
                                    {"route", field.route}, {"layout", field.layout}, {"state", field.state},
                                    {"source", field.source}, {"score", field.score}, {"missing", field.missing}});
    }
    const auto& counts = scene_feed::refinements;
    result["refinements"] = {
        {"picture_layer_requests", counts.picture_requests.load(std::memory_order_relaxed)},
        {"picture_layer_bindings", counts.layered_bindings.load(std::memory_order_relaxed)},
        {"masked_motion_submissions", counts.masked_submissions.load(std::memory_order_relaxed)},
        {"masked_motion_compositions", counts.masked_compositions.load(std::memory_order_relaxed)},
        {"hudless_submissions", counts.hudless_submissions.load(std::memory_order_relaxed)},
        {"standing_hudless_submissions", counts.standing_submissions.load(std::memory_order_relaxed)}};
    // These controls only read atomic settings. Keep requested values separate
    // from the delivered inputs and from the live FG owner's route.
    for (const auto* setting : {&kSetHookPoint, &kSetStackPasses, &kSetPassStage[0], &kSetPassStage[1], &kSetPassStage[2],
                                 &kSetSceneFeed, &kSetScenePictureLayers, &kSetSceneInterfaceStands,
                                 &kSetMotionEstimator, &kSetUnifiedDlssSr, &kSetDlssSrMode,
                                 &kSetIndependentFg, &kSetFgInput,
                                 &kSetIndependentDxgiBackend, &kSetDlssMfgModel}) {
      result["requested"][setting->key] = preset_ui::ReadSetting(setting->key);
    }
    // Process-wide last SDK acceptance per D3D stage. Do not attribute it to
    // any swapchain or turn it into a GPU, delivery or display receipt.
    struct BridgeSnapshot {
      BridgeNrHistory history;
      decltype(bridge_cpu_timing) cpu;
      uint64_t waits, wait_ns, failures;
    } bridge_snapshot{};
    NativeSrSnapshot12 native_sr;
    decltype(NrPassDiagnosticEpochs()) pass_epochs{};
    const auto stages = [&]() -> std::optional<decltype(stage_telemetry)> {
      // Only this DEV pipe worker waits. A double NR pass can occupy most
      // of a frame. Never wait on the renderer or synthesize an old snapshot.
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
      do {
        RuntimeTryLock lock(runtime_mutex);
        if (lock.owns_lock()) {
          // Capture the scene plan together with the private reader and SDK receipts.
          read_outputs();
          native_sr.ReadLocked();
          pass_epochs = NrPassDiagnosticEpochs();
          bridge_snapshot = {bridge_nr_history, bridge_cpu_timing, bridge_completion_waits,
                             bridge_completion_wait_ns, bridge_completion_failures};
          return stage_telemetry;
        }
        Sleep(1);
      } while (std::chrono::steady_clock::now() < deadline);
      return {};
    }();
    if (!stages) read_outputs();
    const auto now = SteadyNowNs();
    result["nr_stages"] = nullptr;
    result["nr_dx11_bridge"] = nullptr;
    if (stages) {
      const auto& history = bridge_snapshot.history;
      Json recent = Json::array();
      const auto retained = std::min<uint64_t>(history.count, history.recent.size());
      for (uint64_t index = history.count - retained; index < history.count; ++index) {
        const auto& create = history.recent[index % history.recent.size()];
        recent.push_back({
            {"sequence", index + 1}, {"stage", stage_plan::Name(create.stage)}, {"pass", create.pass},
            {"source_generation", create.source_generation}, {"sr_token", create.sr_token},
            {"configuration", create.configuration}, {"layout", create.layout},
            {"started_ns", create.started_ns}, {"duration_ns", create.duration_ns},
            {"extent", create.extent}, {"flags", create.flags}, {"hdr_mode", create.hdr_mode}, {"preset", create.preset},
            {"created", create.created}, {"core", create.core}, {"result", create.result}, {"retry", create.retry},
            {"first_resolution", create.first_resolution}, {"rebuild_existing", create.existing_model},
            {"dimensions", create.dimensions}, {"configuration_changed", create.configuration_changed},
            {"hdr_changed", create.hdr_changed}, {"flags_changed", create.flags_changed},
            {"new_surfaces", create.new_surfaces}, {"new_workset", create.new_workset},
            {"recycled_workset", create.recycled_workset}, {"issued", create.issued},
            {"waited", create.waited}, {"wait_ns", create.wait_ns}});
      }
      const auto timing = [](const BridgeCpuTiming& cpu) {
        return Json{{"samples", cpu.samples}, {"input_ns", cpu.input_ns}, {"submit_ns", cpu.submit_ns},
                    {"completion_ns", cpu.completion_ns}, {"return_ns", cpu.return_ns}};
      };
      result["nr_dx11_bridge"] = {
          {"count", history.count}, {"recent", std::move(recent)},
          {"waits", bridge_snapshot.waits}, {"wait_ns", bridge_snapshot.wait_ns}, {"failures", bridge_snapshot.failures},
          {"render", timing(bridge_snapshot.cpu[1])}, {"upscaled_or_present", timing(bridge_snapshot.cpu[0])}};
      for (size_t index = 0; index < stages->size(); ++index) {
        const auto& stats = (*stages)[index];
        const auto& last = stats.last_evaluate;
        Json passes = Json::array();
        for (size_t pass = 0; pass < stats.pass_evaluations.size(); ++pass) {
          const auto& observed = stats.pass_evaluations[pass];
          Json row{{"pass", pass + 1}, {"accepted", observed.accepted}};
          // An edit reuse, partial stack or skipped group has no new Evaluate for the missing Pass.
          if (observed.sequence && observed.group == stats.groups && observed.epochs == pass_epochs
              && !last.source_released && observed.source_generation == last.source_generation) {
            row.update({{"sequence", observed.sequence}, {"observed_ns", observed.observed_ns},
                        {"succeeded", observed.succeeded}, {"guides_accepted", observed.scene.usable}});
            if (observed.scene.usable) {
              row["motion"] = scene_feed::Name(observed.scene.motion);
              row["depth"] = scene_feed::Name(observed.scene.depth);
            }
          }
          passes.push_back(std::move(row));
        }
        result["nr_stages"][stage_plan::Name(static_cast<stage_plan::Stage>(index))] = {
            {"group", stats.groups}, {"source_generation", last.source_generation}, {"passes", std::move(passes)},
            {"accepted", stats.accepted}, {"sequence", last.sequence}, {"observed_ns", last.observed_ns},
            {"released", last.source_released}, {"guides_accepted", last.scene.usable},
            {"motion", scene_feed::Name(last.scene.motion)}, {"depth", scene_feed::Name(last.scene.depth)},
            {"reset", last.reset_sent}, {"pass", last.sequence ? Json(last.pass + 1) : Json(nullptr)}};
      }
    }
    const auto pass = sr::scene_dx11::Snapshot();
    result["dx11"] = {{"matches", pass.matches}, {"decoded", pass.decoded}, {"ambiguous", pass.ambiguous},
                      {"attempts", pass.attempts}, {"bypassed", pass.bypassed}, {"failed", pass.failed},
                      {"commits", pass.commits}, {"undelivered", pass.undelivered},
                      {"conditional", pass.conditional}, {"original", pass.original}, {"invalid_receipts", pass.invalid_receipts},
                      {"write_rejected", pass.write_rejected}, {"stale_generation", pass.stale_generation},
                      {"last_write_failure", scene_feed::dx11::ue4::WriteFailureName(pass.last_write_failure)},
                      {"last_epoch", pass.last_epoch}, {"last_sequence", pass.last_sequence},
                      {"render_width", pass.render_width}, {"render_height", pass.render_height},
                      {"output_width", pass.output_width}, {"output_height", pass.output_height},
                      {"upscaled_commits", pass.upscaled_commits},
                      {"cpu_us", {{"decode", pass.decode_us}, {"gate", pass.gate_us},
                                  {"evaluate", pass.evaluate_us}, {"write", pass.write_us}}},
                      {"constants", scene_feed::dx11::ConstantStatus()}};
    const auto& phase = pass.ue4_phase;
    result["dx11"]["ue4_phase"] = {
        {"checks", phase.checks}, {"prepare_failed", phase.prepare_failed}, {"not_queued", phase.not_queued},
        {"pending", phase.pending}, {"failed", phase.failed}, {"invalid_view", phase.invalid_view},
        {"mismatch", phase.mismatch}, {"verified", phase.verified}};
    const auto& engine = pass.engine;
    result["dx11"]["engine"] = {
        {"id", scene_feed::engine::Name(engine.id)}, {"family", scene_feed::engine::FamilyName(engine.family)},
        {"confidence", scene_feed::engine::ConfidenceName(engine.confidence)},
        {"strong", engine.strong}, {"weak", engine.weak}, {"competing", engine.ambiguous},
        {"major", engine.major}, {"minor", engine.minor}, {"modules_complete", engine.modules_complete},
        {"matches", pass.engine_matches}, {"decoded", pass.engine_decodes}};
    // Process-wide observation counters. Actual per-consumer bindings are
    // recorded separately for each application output and source sequence.
    namespace depth12 = scene_feed::dx12::depth_diagnostics;
    result["dx12"]["sr"] = stages ? native_sr.Report() : Json(nullptr);
    namespace fsr2 = embedded_fsr2::diagnostics;
    result["dx12"]["embedded_fsr2"] = {
        {"layouts", fsr2::layouts.load(std::memory_order_relaxed)}, {"listed", fsr2::listed.load(std::memory_order_relaxed)},
        {"owned", fsr2::owned.load(std::memory_order_relaxed)}, {"armed", fsr2::armed.load(std::memory_order_relaxed)},
        {"eligible", fsr2::eligible.load(std::memory_order_relaxed)}, {"shadows", fsr2::shadows.load(std::memory_order_relaxed)},
        {"rooted", fsr2::rooted.load(std::memory_order_relaxed)}, {"heaps", fsr2::heaps.load(std::memory_order_relaxed)},
        {"reflected", fsr2::reflected.load(std::memory_order_relaxed)}, {"input_views", fsr2::input_views.load(std::memory_order_relaxed)},
        {"dispatches", fsr2::dispatches.load(std::memory_order_relaxed)}, {"bindings", fsr2::bindings.load(std::memory_order_relaxed)},
        {"pyramids", fsr2::pyramids.load(std::memory_order_relaxed)}, {"inputs", fsr2::inputs.load(std::memory_order_relaxed)},
        {"accumulations", fsr2::accumulations.load(std::memory_order_relaxed)},
        {"readable_buffers", fsr2::readable.load(std::memory_order_relaxed)},
        {"constants", fsr2::constants.load(std::memory_order_relaxed)}, {"matches", fsr2::matches.load(std::memory_order_relaxed)},
        {"recorded_replacements", fsr2::replacements.load(std::memory_order_relaxed)}};
    result["dx12"]["scene_depth"] = {
        {"armed", depth12::armed.load(std::memory_order_relaxed)}, {"closed", depth12::closed.load(std::memory_order_relaxed)},
        {"registered", depth12::registered.load(std::memory_order_relaxed)}, {"reused", depth12::reused.load(std::memory_order_relaxed)},
        {"forwarded", depth12::forwarded.load(std::memory_order_relaxed)},
        {"rejected_pending", depth12::rejected_pending.load(std::memory_order_relaxed)},
        {"rejected_content", depth12::rejected_content.load(std::memory_order_relaxed)},
        {"confirmed", depth12::confirmed.load(std::memory_order_relaxed)}, {"delivered", depth12::delivered.load(std::memory_order_relaxed)}};
    result["dx11"]["graph"] = scene_feed::dx11::GraphStatus();
    result["dx11"]["audit"] = {
        {"active", pass.audit_active}, {"observations", pass.audited}, {"depth_frames", pass.depth_deliveries}};
    result["dx11"]["unity_camera"] = {{"events", pass.unity_events}, {"fields", pass.unity_fields},
                                      {"attempts", pass.unity_attempts}, {"commits", pass.unity_commits}};
    if (pass.audit_active) {
      result["dx11"]["audit"].update({
          {"state", ::scene_feed::live_policy::AuditStateName(pass.audit_state)},
          {"pairs", pass.audit_pairs}, {"skipped", pass.audit_skipped}, {"ratio", pass.audit_ratio},
          {"flip_known", pass.flip_known}, {"partial_motion", pass.partial_motion},
          {"depth_direction_known", pass.depth_direction_known}, {"camera_frames", pass.camera_frames},
          {"depth_orientation_known", pass.depth_orientation_known}, {"depth_flipped", pass.depth_flipped},
          {"watch_windows", pass.watch_windows}, {"motion_losses", pass.motion_losses},
          {"jitter_candidates", pass.jitter_candidates}, {"jitter_period", pass.jitter_period},
          {"phase_known", pass.phase_known}, {"camera_pair", pass.camera_pair},
          {"motion_convention_known", pass.convention_known}, {"convention_votes", pass.convention_votes},
          {"raw_includes_jitter", pass.raw_includes_jitter},
          {"motion_checks", pass.motion_checks}, {"motion_receipts", pass.motion_receipts},
          {"motion_deliveries", pass.motion_deliveries}});
      if (pass.native_pixels || pass.reconstructed_pixels || pass.unknown_pixels) {
        result["dx11"]["audit"]["coverage"] = {
            {"game", pass.native_pixels}, {"reconstructed", pass.reconstructed_pixels}, {"unknown", pass.unknown_pixels}};
      }
    }
    result["dx11"]["sr_changes"] = SrChangesDx11(sr::internal::ReadChangesDx11());
    for (const auto& slot : outputs) {
      if (!slot.frame.output) continue;
      const auto& plan = slot.plan;
      Json consumers = Json::object();
      constexpr auto& names = scene_feed::CONSUMER_NAMES;
      for (size_t i = 0; i < names.size(); ++i) {
        const auto& receipt = slot.consumers[i];
        consumers[names[i]] = {{"sequence", receipt.sequence}, {"count", receipt.count},
            {"recent", slot.Recent(static_cast<scene_feed::Consumer>(i), now)},
            {"motion", scene_feed::Name(receipt.motion)}, {"depth", scene_feed::Name(receipt.depth)}};
      }
      if (slot.rejected_input.Valid() && slot.LatestGameTaa() && slot.Recent(scene_feed::Consumer::GAME_TAA, now)) {
        auto& original = consumers["game_taa"];
        original["reason"] = "render_size_mismatch";
        original["render"] = {slot.rejected_input.render_width, slot.rejected_input.render_height};
        original["output"] = {slot.rejected_input.output_width, slot.rejected_input.output_height};
      }
      if (slot.sr_size.Valid() && slot.Recent(scene_feed::Consumer::SR, now)
          && !(slot.LatestGameTaa() && slot.Recent(scene_feed::Consumer::GAME_TAA, now))) {
        auto& sr_read = consumers["sr"];
        sr_read["stage"] = plan.demand.sr_at_present ? "present" : "pre_postprocess";
        sr_read["render"] = {slot.sr_size.render_width, slot.sr_size.render_height};
        sr_read["output"] = {slot.sr_size.output_width, slot.sr_size.output_height};
      }
      result["outputs"].push_back({{"generation", slot.frame.output.generation}, {"epoch", slot.epoch},
          {"sequence", slot.frame.source.sequence}, {"observed_ns", slot.observed_ns},
          {"width", slot.frame.region.width}, {"height", slot.frame.region.height},
          {"availability", scene_feed::Name(scene_feed::AvailabilityAt(slot, now))}, {"motion_available", plan.evidence.motion},
          {"depth_available", plan.evidence.depth}, {"jitter", plan.evidence.jitter},
          {"exact_view", plan.evidence.exact_view}, {"reliable_pair", plan.reliable_pair},
          {"native_motion", plan.native_motion}, {"native_depth", plan.native_depth},
          {"reconstructed_motion", plan.reconstructed_motion},
          {"motion_source", scene_feed::Name(plan.evidence.motion ? plan.evidence.motion_source : scene_feed::Source::NONE)},
          {"depth_source", scene_feed::Name(plan.evidence.depth ? plan.evidence.depth_source : scene_feed::Source::NONE)},
          {"estimate_motion", plan.estimate_motion}, {"forced_flow", plan.forced_flow},
          {"demand", {{"nr", plan.demand.nr}, {"sr", plan.demand.sr}, {"fg", plan.demand.fg},
                      {"allow_estimation", plan.demand.allow_estimation},
                      {"prefer_estimated_motion", plan.demand.prefer_estimated_motion},
                      {"sr_at_present", plan.demand.sr_at_present},
                      {"sr_requires_flow", plan.demand.sr && plan.demand.sr_at_present && plan.estimate_motion}}},
          {"consumers", std::move(consumers)}});
    }
    accepted = true;
  } else {
    if (action == "arm") {
      if (!scene_feed::Enabled()) return {{"ok", false}, {"reason", "scene_feed_disabled"}};
      const auto path = request.find("output_directory");
      const auto frames = request.value("frames", Json(nullptr));
      const auto shader = request.value("shader", Json(0u));
      const auto width = request.value("crop_width", Json(1280u));
      const auto height = request.value("crop_height", Json(720u));
      if (path != request.end() && path->is_string() && frames.is_number_unsigned() && frames <= 32u
          && shader.is_number_unsigned() && shader <= UINT32_MAX
          && width.is_number_unsigned() && width <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
          && height.is_number_unsigned() && height <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
        const auto& utf8 = path->get_ref<const std::string&>();
        std::filesystem::path resolved;
        std::error_code ec;
        if (screenshot::ResolveCaptureParent(std::filesystem::path(std::u8string(utf8.begin(), utf8.end())), &resolved)
            && std::filesystem::is_empty(resolved, ec) && !ec
            && !dev_census::active.load(std::memory_order_acquire)
            && capture::ArmCapture(frames.get<uint32_t>(), shader.get<uint32_t>(), width.get<uint32_t>(),
                                   height.get<uint32_t>())) {
          directory = std::move(resolved);
          scene_capture_active.store(true, std::memory_order_release);
          accepted = true;
        }
      }
    } else if (action == "cancel") {
      capture::CancelCapture();
      directory.clear();
      accepted = true;
    } else if (action == "status") {
      std::filesystem::path resolved;
      accepted = directory.empty() || (screenshot::ResolveCaptureParent(directory, &resolved)
          && resolved == directory && capture::SaveCapture(directory));
    }
    result = capture::CaptureStatus();
    if (!result["armed"].get<bool>() && result["pending"] == 0) {
      scene_capture_active.store(false, std::memory_order_release);
    }
  }
  return {{"ok", accepted}, {"status", accepted ? "complete" : "rejected"},
      {"reason", accepted ? "" : "invalid_or_unavailable_scene_capture"}, {"state", ProcessIdentityState()},
      {"scene_feed", std::move(result)}};
}

inline bool IsolatedProfileStorage() {
  namespace scope = dev_artifact_scope;
  const auto& path = profile_ui::storage_path;
  return scope::requested && scope::redirected_profiles && !scope::directory.empty()
      && profile_ui::loaded && path.filename() == L"slots.json"
      && path.parent_path().parent_path() == scope::directory / L"Profiles";
}

// Only expose fixed positions and transaction state. Names and storage diagnostics may contain private data.
inline Json ProfileStatus() {
  namespace profile = profile_ui;
  const bool pending = profile::Busy() || profile::pending_action != profile::Action::NONE
      || profile::first_install.pending || profile::Resetting() || FgConfigurationPending();
  const bool failed = profile::save_failed || profile::reset.recovery_failed;
  const bool saved = profile::loaded && profile::state.revision != 0 && !pending && !profile::dirty && !failed;
  auto populated = Json::array();
  auto modified = Json::array();
  for (const auto& slot : profile::state.slots) {
    populated.push_back(profile::loaded && slot.populated);
    if (modified.size() < 3) modified.push_back(profile::loaded && profile::HasOverrides(slot));
  }
  const auto plan = RequestedStagePlan();
  return {{"isolated", IsolatedProfileStorage()}, {"loaded", profile::loaded}, {"writable", profile::ResetWritable()},
          {"active", profile::loaded && profile::active >= 0 ? Json(profile::active + 1) : Json(nullptr)},
          {"populated", std::move(populated)}, {"modified", std::move(modified)},
          {"pending", pending}, {"applying", profile::applying}, {"dirty", profile::dirty},
          {"saved", saved}, {"save_failed", failed}, {"serial", profile::serial}, {"revision", profile::state.revision},
          {"lite_requested", LiteAutomaticRequested()}, {"lite_effective", LiteAutomatic()},
          {"lite_present_candidate", LitePresentCandidate()},
          {"planned_stage", plan.valid && plan.pass_count ? Json(stage_plan::Name(plan.effective[0])) : Json(nullptr)}};
}

inline Json Execute(const Json& request, reshade::api::effect_runtime* frame_runtime = nullptr) {
  const auto id = request.find("id");
  if (!request.is_object() || id == request.end() || !id->is_string()
      || id->get_ref<const std::string&>().empty() || id->get_ref<const std::string&>().size() > 96
      || !std::all_of(id->get_ref<const std::string&>().begin(), id->get_ref<const std::string&>().end(),
          [](unsigned char value) { return std::isalnum(value) || value == '-' || value == '_' || value == '.'; })) {
    return {{"ok", false}, {"status", "rejected"}, {"reason", "invalid_request_id"}};
  }
  const auto operation = request.find("op");
  if (operation == request.end() || !operation->is_string()) {
    return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "invalid_operation"}};
  }
  if (*operation == "dlss_mfg_phase_probe") {
    return dlss_mfg_phase_probe::Execute(request, ProcessIdentityState(), queue_tracking_active.load());
  }
  if (*operation == "monitor_render_probe") {
    Json response{{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "invalid_probe_request"},
        {"state", ProcessIdentityState()}};
    if (last_request.is_object() && last_request["id"] == *id) {
      if (request == last_request) return last_receipt;
      response["reason"] = "request_id_reused";
      return response;
    }
    const auto action = request.find("action");
    const auto mode = request.find("mode");
    if (action == request.end() || !action->is_string()) return response;
    const bool change_mode = *action == "start" || *action == "set";
    if (change_mode) {
      if (request.size() != 4 || mode == request.end() || !mode->is_string()
          || (*mode != "normal" && *mode != "no_draw")) return response;
    } else if (request.size() != 3 || (*action != "status" && *action != "stop" && *action != "reset")) {
      return response;
    }
    auto& probe = monitor_render_probe;
    std::unique_lock lock(probe.mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
      response["reason"] = "probe_busy";
      return response;
    }
    const auto previous = probe.control.load(std::memory_order_relaxed);
    auto requested_mode = static_cast<MonitorRenderProbeMode>(previous & 3u);
    if (*action == "set" && requested_mode == MonitorRenderProbeMode::OFF) {
      response["reason"] = "probe_not_running";
      return response;
    }
    if (change_mode) {
      requested_mode = (*mode == "no_draw" ? MonitorRenderProbeMode::NO_DRAW : MonitorRenderProbeMode::NORMAL);
    } else if (*action == "stop") {
      requested_mode = MonitorRenderProbeMode::OFF;
    }
    if (*action == "start" || *action == "reset") {
      probe.totals = {};
      probe.missed_samples.store(0, std::memory_order_relaxed);
    }
    if (*action != "status") {
      probe.control.store(((previous & ~uint64_t{3}) + 4) | static_cast<uint64_t>(requested_mode), std::memory_order_release);
    }
    const auto totals = probe.totals;
    const auto missed = probe.missed_samples.load(std::memory_order_relaxed);
    lock.unlock();
    response["ok"] = true;
    response["status"] = (*action == "status" ? "observed" : "applied");
    response["reason"] = "monitor_render_probe";
    response["probe"] = {{"enabled", requested_mode != MonitorRenderProbeMode::OFF},
        {"mode", requested_mode == MonitorRenderProbeMode::NO_DRAW ? "no_draw" : "normal"},
        {"monitor_requested", monitor_requested.load()}, {"frames", totals.frames},
        {"draw_frames", totals.draw_frames}, {"skipped_frames", totals.skipped_frames},
        {"prep_wall_ns", totals.prep_wall_ns}, {"draw_wall_ns", totals.draw_wall_ns},
        {"prep_thread_cpu_100ns", totals.prep_thread_cpu_100ns}, {"draw_thread_cpu_100ns", totals.draw_thread_cpu_100ns},
        {"prep_thread_cycles", totals.prep_thread_cycles}, {"draw_thread_cycles", totals.draw_thread_cycles},
        {"cpu_samples", totals.cpu_samples}, {"cycle_samples", totals.cycle_samples},
        {"missed_samples", missed}};
    if (*action != "status") {
      last_request = request;
      last_receipt = response;
    }
    return response;
  }
  if (*operation == "online_update") {
    if (last_request.is_object() && last_request["id"] == *id) {
      if (request == last_request) return last_receipt;
      return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "request_id_reused"}};
    }
    const auto action = request.find("action");
    if (action == request.end() || !action->is_string()) {
      return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "invalid_action"}};
    }
    bool accepted = false;
    std::string reason = "invalid_action";
    if (*action == "status") {
      accepted = true;
      reason = "observed";
    } else if (*action == "check") {
      accepted = update::StartCheck();
      reason = "check_requested";
    } else if (*action == "download") {
      accepted = update::StartDownload();
      reason = "download_requested";
    } else if (*action == "auto_check") {
      if (const auto value = request.find("enabled"); value != request.end() && value->is_boolean()) {
        update::SetAutoCheck(value->get<bool>());
        accepted = true;
        reason = "preferences_updated";
      }
    } else if (*action == "download_directory") {
      if (const auto value = request.find("directory"); value != request.end() && value->is_string()) {
        try {
          const auto& utf8 = value->get_ref<const std::string&>();
          accepted = update::SetDownloadDirectory(std::filesystem::path(std::u8string(utf8.begin(), utf8.end())));
          reason = "directory_requested";
        } catch (const std::filesystem::filesystem_error&) {
          reason = "invalid_directory";
        }
      }
    } else if (*action == "choose_directory") {
      accepted = update::ChooseDirectory();
      reason = "directory_dialog_requested";
    } else if (*action == "open_directory") {
      const auto completed = request.find("completed");
      if (completed == request.end() || completed->is_boolean()) {
        accepted = update::OpenDirectory(completed != request.end() && completed->get<bool>());
        reason = "directory_open_requested";
      }
    } else if (*action == "open_release") {
      accepted = update::OpenRelease();
      reason = "release_page_requested";
    }
    const auto snapshot = update::GetSnapshot();
    const auto path_text = [](const std::filesystem::path& path) {
      const auto value = path.u8string();
      return std::string(value.begin(), value.end());
    };
    const auto failure = [](const update::Failure& error) {
      return Json{{"code", static_cast<uint32_t>(error.code)}, {"os_code", error.os_code}, {"http_status", error.http_status}};
    };
    Json state{{"busy", snapshot.busy}, {"auto_check", snapshot.settings.auto_check},
        {"next_auto_check_utc", snapshot.settings.next_auto_check_utc},
        {"check_state", static_cast<uint32_t>(snapshot.check_state)}, {"stale", snapshot.stale},
        {"download_state", static_cast<uint32_t>(snapshot.download_state)},
        {"downloaded_bytes", snapshot.downloaded_bytes}, {"download_size", snapshot.download_size},
        {"retry_after_utc", snapshot.retry_after_utc},
        {"check_error", failure(snapshot.check_error)}, {"download_error", failure(snapshot.download_error)},
        {"action_error", failure(snapshot.action_error)},
        {"addon_directory", path_text(snapshot.addon_directory)},
        {"download_directory", path_text(snapshot.settings.download_directory)},
        {"completed_path", path_text(snapshot.completed_path)},
        {"release_tag", snapshot.release ? Json(snapshot.release->tag) : Json(nullptr)}};
    Json response{{"id", *id}, {"ok", accepted}, {"status", accepted ? "accepted" : "rejected"},
        {"reason", reason}, {"state", ProcessIdentityState()}, {"update", std::move(state)}};
    if (*action != "status") {
      last_request = request;
      last_receipt = response;
    }
    return response;
  }
  if (*operation == "native_ui_alpha_preflight") {
    const auto action = request.find("action");
    if (action == request.end() || !action->is_string()
        || (*action != "arm" && *action != "status" && *action != "stop")) {
      return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "invalid_action"}};
    }
    const bool nr_disabled = !enabled.load() && !shutting_down.load();
    if (*action == "arm" && !nr_disabled) {
      return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "requires_nr_disabled"}};
    }
    auto result = native_ui_alpha_observation::Control(action->get_ref<const std::string&>(), nr_disabled);
    result["id"] = *id;
    result["ok"] = true;
    result["status"] = "observed";
    result["state"] = ProcessIdentityState();
    return result;
  }
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
  const bool xefg_operation = *operation == "xefg_present_probe";
  const auto xefg_snapshot = [&]() {
    const auto observed = xefg_present_probe::CopySnapshot();
    Json bindings = Json::array(), events = Json::array();
    for (const auto& binding : observed.bindings) {
      if (binding.init_serial == 0) continue;
      Json queues = Json::array();
      for (uint32_t index = 0; index < std::min<uint32_t>(binding.buffer_count, xefg_present_probe::kMaxBuffers); ++index) {
        queues.push_back(binding.queues[index]);
      }
      const auto& tag = binding.tag_control;
      const bool tag_generation = binding.live && binding.bound && !binding.resizing
          && tag.context_generation == binding.context_generation && tag.buffer_generation == binding.buffer_generation;
      bindings.push_back({{"init_serial", binding.init_serial}, {"slot", binding.key.slot}, {"module", binding.key.module},
          {"handle", binding.key.handle}, {"factory", binding.key.factory}, {"hwnd", binding.key.window},
          {"module_path", binding.key.module_path}, {"module_path_available", !binding.key.module_path.empty()},
          {"width", binding.created.width}, {"height", binding.created.height}, {"format_dxgi", binding.created.format},
          {"application_swapchain", binding.key.application_swapchain}, {"context", binding.context},
          {"context_epoch", binding.context_epoch}, {"context_generation", binding.context_generation},
          {"native_swapchain", binding.created.swapchain}, {"create_queue", binding.created.queue},
          {"device", binding.created.device}, {"native_method_module", binding.created.method_module},
          {"hooks_ready", binding.created.hooks_ready}, {"buffer_count", binding.buffer_count},
          {"buffer_generation", binding.buffer_generation}, {"present_queues", std::move(queues)},
          {"tag_control", {{"same_generation", tag_generation}, {"entered", tag.entered}, {"returned", tag.returned},
              {"external_calls", tag.external_calls}, {"external_false_calls", tag.external_false_calls},
              {"conflicts", tag.conflicts}, {"own_true_call", tag.own_true_call}, {"own_window_conflicts", tag.own_window_conflicts},
              {"last_entry", tag.last_entry}, {"last_return", tag.last_return}, {"tag_in_flight", tag.in_flight},
              {"value_available", tag_generation && tag.value_available},
              {"observed_value", tag_generation && tag.value_available ? Json(tag.enabled) : Json(nullptr)},
              {"own_on_window_valid", tag_generation && tag.value_available && tag.enabled && tag.in_flight == 0
                  && tag.own_true_call != 0 && tag.own_window_conflicts == 0}}},
          {"live", binding.live}, {"bound", binding.bound}, {"resizing", binding.resizing}, {"reason", binding.reason},
          {"present_api_calls", binding.present_calls}, {"successful_present_api_calls", binding.successful_present_calls},
          {"test_api_calls", binding.test_calls}, {"last_present_serial", binding.last_present_serial},
          {"last_present_index", binding.last_present_index}, {"last_present_result", binding.last_present_result}});
    }
    constexpr std::array<const char*, 8> names{"init_begin", "init_return", "create_return", "present_before", "present_return",
        "resize_before", "resize_return", "invalidated"};
    const auto count = std::min<uint64_t>(observed.sequence, observed.events.size());
    for (uint64_t sequence = observed.sequence - count + 1; sequence <= observed.sequence && count != 0; ++sequence) {
      const auto& event = observed.events[(sequence - 1) % observed.events.size()];
      events.push_back({{"kind", names[static_cast<size_t>(event.kind)]}, {"sequence", event.sequence},
          {"init_serial", event.init_serial}, {"buffer_generation", event.buffer_generation}, {"present_serial", event.present_serial},
          {"swapchain", event.swapchain}, {"queue", event.queue}, {"thread_id", event.thread_id}, {"method", event.method},
          {"buffer_index", event.index}, {"flags", event.flags}, {"result", event.result}, {"reason", event.reason}});
    }
    const auto& pending = observed.pending;
    const auto& debug = observed.debug_calls;
    Json debug_calls = Json::array();
    const auto debug_count = std::min<uint64_t>(debug.entered, debug.calls.size());
    for (uint64_t call_id = debug.entered - debug_count + 1; call_id <= debug.entered && debug_count != 0; ++call_id) {
      const auto& call = debug.calls[(call_id - 1) % debug.calls.size()];
      debug_calls.push_back({{"call_id", call.call_id}, {"enter_sequence", call.enter_sequence},
          {"return_sequence", call.return_sequence}, {"feature", call.feature}, {"value", call.value}, {"argument", call.argument},
          {"own_job_id", call.own_job_id}, {"source", call.own_job_id != 0 ? "nexus_apply_tag" : "external"},
          {"caller_address", call.caller_address}, {"caller_module", call.caller_module},
          {"caller_path", call.caller_path}, {"caller_path_available", !call.caller_path.empty()},
          {"native_present_serial", call.native_present_serial},
          {"entered_ms", call.entered_ms}, {"returned_ms", call.returned_ms},
          {"entered_thread", call.entered_thread}, {"returned_thread", call.returned_thread},
          {"returned", call.returned}, {"result", call.result},
          {"target", {{"slot", call.target.slot}, {"module", call.target.module}, {"handle", call.target.handle},
              {"init_serial", call.target.init_serial}, {"context", call.target.context},
              {"context_generation", call.target.context_generation}, {"buffer_generation", call.target.buffer_generation}}}});
    }
    const auto calibration = xefg_present_probe::CopyCalibration();
    const auto control = xefg_present_probe::CopyControl();
    constexpr std::array<const char*, 4> control_actions{"baseline", "arm", "poll", "stop"};
    constexpr std::array<const char*, 8> control_phases{"idle", "queued", "waiting_lifecycle", "sdk_entered",
        "returned", "cancelled", "expired", "rejected"};
    const auto capture = screenshot::CopyXefgCaptureStatus();
    return Json{{"enabled", true}, {"stopped", observed.stopped}, {"evidence", xefg_present_probe::kEvidence},
            {"present_serial_kind", "api_call_not_physical_frame_or_source_id"},
            {"gpu_copy_enabled", calibration.active}, {"sdk_debug_called", calibration.api_sequence != 0},
            {"pending", {{"active", pending.active}, {"init_serial", pending.serial}, {"slot", pending.key.slot},
                {"module", pending.key.module}, {"handle", pending.key.handle}, {"factory", pending.key.factory}, {"hwnd", pending.key.window},
                {"owner_thread", pending.owner_thread}, {"candidates", pending.candidates}, {"creates_inflight", pending.creates_inflight},
                {"ambiguous", pending.ambiguous}, {"factory_hooks_ready", pending.factory_hooks_ready}}},
            {"rejected_creates", observed.rejected_creates}, {"stale_returns", observed.stale_returns}, {"overflow", observed.overflow},
            {"event_capacity", observed.events.size()}, {"event_sequence", observed.sequence}, {"bindings", std::move(bindings)},
            {"events", std::move(events)},
            {"debug_calls", {{"scope", "observed_export_calls_not_getter_or_pixels"},
                {"capacity", debug.calls.size()}, {"sequence", debug.sequence}, {"entered", debug.entered},
                {"returned", debug.returned}, {"in_flight", debug.in_flight}, {"overwritten", debug.overwritten},
                {"overwritten_unreturned", debug.overwritten_unreturned}, {"stale_returns", debug.stale_returns},
                {"calls", std::move(debug_calls)}}},
            {"control", {{"job_id", control.job_id}, {"request_id", control.request_id},
                {"action", control_actions[static_cast<size_t>(control.action)]},
                {"phase", control_phases[static_cast<size_t>(control.phase)]}, {"finished", control.finished},
                {"accepted", control.accepted}, {"cancel_requested", control.cancel_requested},
                {"sdk_entered", control.sdk_entered}, {"sdk_returned", control.sdk_returned},
                {"api_result_available", control.api_result_available}, {"result", control.result},
                {"queued_thread", control.queued_thread}, {"worker_thread", control.worker_thread},
                {"lifecycle_thread", control.lifecycle_thread}, {"sdk_entered_thread", control.sdk_entered_thread},
                {"sdk_returned_thread", control.sdk_returned_thread}, {"queued_ms", control.queued_ms},
                {"waiting_ms", control.waiting_ms}, {"lifecycle_ms", control.lifecycle_ms},
                {"sdk_entered_ms", control.sdk_entered_ms}, {"sdk_returned_ms", control.sdk_returned_ms},
                {"finished_ms", control.finished_ms}, {"reason", control.reason},
                {"target", {{"slot", control.target.slot}, {"module", control.target.module}, {"handle", control.target.handle},
                    {"init_serial", control.target.init_serial}, {"context", control.target.context},
                    {"context_generation", control.target.context_generation}, {"buffer_generation", control.target.buffer_generation}}}}},
            {"calibration", {{"init_serial", calibration.target.init_serial}, {"baseline_known", calibration.baseline_known},
                {"baseline_value", false}, {"previous_state", "Unknown"}, {"original_restore", "NotClaimed"},
                {"baseline_result", calibration.baseline_result}, {"tag_result", calibration.tag_result},
                {"restore_result", calibration.restore_result}, {"tag_enabled", calibration.tag_enabled},
                {"active", calibration.active}, {"restore_pending", calibration.restore_pending}, {"cancelled", calibration.cancelled},
                {"generation", calibration.generation}, {"api_sequence", calibration.api_sequence},
                {"requested", calibration.requested}, {"attempted", calibration.attempted}, {"accepted", calibration.accepted},
                {"submitted", calibration.submitted}, {"deadline_ms", calibration.deadline_ms},
                {"reason", calibration.reason}, {"classification", "Unknown"}}},
            {"capture", {{"capture_id", capture.capture_id}, {"status", capture.status}, {"reason", capture.reason},
                {"recorded", capture.recorded}, {"written", capture.written}, {"blocked", capture.blocked},
                {"last_serial", capture.last_serial}, {"drained", capture.drained}}}};
  };
  if (xefg_operation && request.value("action", Json(nullptr)) == "status") {
    return {{"id", *id}, {"ok", true}, {"status", "observed"}, {"state", ProcessIdentityState()}, {"probe", xefg_snapshot()}};
  }
#endif
  if (*operation == "upscaled_replay_capture") {
    const auto action = request.value("action", Json(nullptr));
    bool accepted = action == "status";
    if (action == "cancel") {
      screenshot::CancelUpscaledReplay();
      accepted = true;
    } else if (action == "arm") {
      const auto directory = request.find("output_directory");
      const auto frames = request.find("frames");
      if (directory != request.end() && directory->is_string() && frames != request.end()
          && frames->is_number_unsigned() && *frames >= 24u && *frames <= 48u) {
        const auto& utf8 = directory->get_ref<const std::string&>();
        accepted = screenshot::StartUpscaledReplay(
            std::filesystem::path(std::u8string(utf8.begin(), utf8.end())), frames->get<uint32_t>());
      }
    }
    const auto capture = screenshot::ReadUpscaledReplay();
    const auto directory = capture.directory.u8string();
    Json result{{"id", *id}, {"ok", accepted}, {"status", accepted ? capture.phase : "rejected"},
        {"reason", accepted ? capture.reason : "invalid_or_unavailable_replay_request"},
        {"state", ProcessIdentityState()},
        {"capture", {{"directory", std::string(directory.begin(), directory.end())},
             {"requested", capture.requested}, {"recorded", capture.recorded}, {"saved", capture.saved},
             {"payload_bytes", capture.payload_bytes}, {"status", capture.phase}, {"reason", capture.reason}}}};
    if (capture.rejected_plane != nullptr) {
      const auto& desc = capture.rejected_desc;
      result["capture"]["rejected_layout"] = {
          {"plane", capture.rejected_plane}, {"dxgi", static_cast<uint32_t>(desc.Format)},
          {"extent", {desc.Width, desc.Height}}, {"layers", desc.DepthOrArraySize},
          {"samples", desc.SampleDesc.Count}, {"dimension", static_cast<uint32_t>(desc.Dimension)}};
    }
    return result;
  }
  const bool marker_operation = *operation == "fg_output_marker";
  const bool sr_marker_operation = *operation == "sr_output_marker";
  using CaptureKind = video_capture::Kind;
  const auto video_snapshot = [](CaptureKind kind) {
    const auto capture = video_capture::Read(kind);
    const auto directory = capture.directory.u8string();
    Json result{{"capture_id", capture.id}, {"status", capture.phase}, {"reason", capture.reason},
                {"directory", std::string(directory.begin(), directory.end())}};
    if (kind != CaptureKind::VIDEO && capture.id) result["raw"] = capture.kind == CaptureKind::HDR_CAPTURE;
    return result;
  };
  const auto sr_action = (sr_marker_operation ? request.value("action", Json(nullptr)) : Json(nullptr));
  if (sr_action == "video_status" || sr_action == "hdr_status") {
    const bool valid = request.size() == 3;
    const bool hdr_status = sr_action == "hdr_status";
    Json result{{"id", *id}, {"ok", valid}, {"status", valid ? "observed" : "rejected"},
                {"reason", valid ? sr_action : Json("invalid_video_request")},
                {"capture", video_snapshot(hdr_status ? CaptureKind::HDR_CAPTURE : CaptureKind::VIDEO)},
                {"state", ProcessIdentityState()}};
    if (hdr_status && valid) {
      for (const auto* setting : kHdrSettings) {
        result["settings"][setting->key] = preset_ui::ReadSetting(setting->key);
      }
      const auto status = hdr::Snapshot();
      auto& output = result["hdr"];
      output = video_capture::HdrModel(status);
      output.update({{"width", status.width}, {"height", status.height}, {"accepted", status.accepted},
                     {"scratch_bytes", status.scratch_bytes},
                     {"gpu_ms", status.gpu_ms >= 0.f ? Json(status.gpu_ms) : Json(nullptr)}});
    }
    return result;
  }
  const bool consumer_operation = *operation == "fg_consumer_capture";
  const bool frayxel_roi_operation = *operation == "frayxel_hdr_roi";
  const bool benchmark_operation = *operation == "sr_benchmark";
  const bool handoff_capture_operation = *operation == "present_handoff_capture";
  const bool hdr_roi_operation = *operation == "hdr_roi_capture";
  const bool fg_observation_operation = *operation == "fg_execution_observation";
  const auto fg_observation_action = (fg_observation_operation ? request.value("action", Json(nullptr)) : Json(nullptr));
  if (*operation == "profile_slot" && request.size() == 3 && request.value("action", Json(nullptr)) == "status") {
    return {{"id", *id}, {"ok", true}, {"status", "observed"}, {"state", ProcessIdentityState()}, {"profile", ProfileStatus()}};
  }
  const bool compact_operation = *operation == "profile_slot" || marker_operation || sr_marker_operation
      || consumer_operation || benchmark_operation
      || handoff_capture_operation || hdr_roi_operation || fg_observation_operation || frayxel_roi_operation
#if defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
      || xefg_operation
#endif
      ;
  const auto consumer_snapshot = []() {
    const auto capture = screenshot::CopyFgConsumerStatus();
    return Json{{"capture_id", capture.capture_id}, {"status", capture.status},
        {"reason", capture.reason}, {"serial", capture.serial}};
  };
  const auto hdr_roi_snapshot = []() {
    const auto capture = screenshot::CopyHdrSampleStatus();
    const auto utf8 = [](const std::filesystem::path& path) {
      const auto text = path.u8string();
      return std::string(text.begin(), text.end());
    };
    return Json{{"capture_id", capture.capture_id}, {"serial", capture.serial},
        {"status", capture.status}, {"reason", capture.reason}, {"meta", utf8(capture.meta)},
        {"nr_off", utf8(capture.pre_image)}, {"nr_on", utf8(capture.post_image)}};
  };
  const auto marker_snapshot = []() {
    const auto& marker = fg_output_marker_window;
    const auto now = SteadyNowNs();
    return Json{{"request_generation", marker.request_generation}, {"enabled", marker.enabled},
        {"bound", marker.bound}, {"stopped", marker.stopped}, {"reason", marker.reason},
        {"expired", marker.enabled && (now < marker.armed_ns || now - marker.armed_ns >= marker.MAX_DURATION_NS)},
        {"frame_limit", marker.MAX_FRAMES}, {"duration_ms", marker.MAX_DURATION_NS / 1'000'000},
        {"recorded", marker.recorded}, {"refreshes", marker.refreshes}, {"reuses", marker.reuses},
        {"first_sequence", marker.first_sequence}, {"last_sequence", marker.last_sequence},
        {"source", marker.binding.source}, {"source_generation", marker.binding.source_generation},
        {"provider", marker.binding.provider}, {"context", marker.binding.context},
        {"environment_generation", marker.binding.environment_generation},
        {"mode", marker.spatial_witness ? "foveated" : "x2"},
        {"evidence", "marker_recording_not_GPU_completion_or_FG_pixels"}};
  };
  if (marker_operation && request.value("action", Json(nullptr)) == "status") {
    RuntimeTryLock lock(runtime_mutex);
    if (!lock.owns_lock()) {
      return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "runtime_busy"},
          {"state", ProcessIdentityState()}};
    }
    return {{"id", *id}, {"ok", true}, {"status", "observed"}, {"marker", marker_snapshot()},
        {"state", ProcessIdentityState()}};
  }
  if (consumer_operation && request.value("action", Json(nullptr)) == "status") {
    return {{"id", *id}, {"ok", true}, {"status", "observed"}, {"capture", consumer_snapshot()},
        {"state", ProcessIdentityState()}};
  }
  if (benchmark_operation && request.value("action", Json(nullptr)) == "status") {
    return {{"id", *id}, {"ok", true}, {"status", "observed"}, {"capture", control_mask_capture::benchmark::Status()},
        {"state", ProcessIdentityState()}};
  }
  if (handoff_capture_operation && request.value("action", Json(nullptr)) == "status") {
    return {{"id", *id}, {"ok", true}, {"status", "observed"}, {"capture", present_handoff_capture::Status()},
        {"state", ProcessIdentityState()}};
  }
  if (hdr_roi_operation && request.value("action", Json(nullptr)) == "status") {
    const bool valid = request.size() == 3;
    return {{"id", *id}, {"ok", valid}, {"status", valid ? "observed" : "rejected"},
        {"reason", valid ? "hdr_roi_status" : "invalid_hdr_roi_request"},
        {"capture", hdr_roi_snapshot()}, {"state", ProcessIdentityState()}};
  }
  if (*operation == "status" || (fg_observation_action == "status" && request.size() == 3)) {
    const auto spatial = request.find("spatial");
    if (*operation == "status" && spatial != request.end() && !spatial->is_boolean()) {
      return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "invalid_spatial_status"},
          {"state", ProcessIdentityState()}};
    }
    const bool include_spatial = (*operation == "status" && spatial != request.end() && spatial->get<bool>());
    auto state = Snapshot(include_spatial);
    Json response{{"id", *id}, {"ok", true}, {"status", "observed"}, {"state", state},
        {"identity", state.value("identity", Json(nullptr))},
        {"receipt", request.contains("query_id") && last_request.is_object()
                && request["query_id"] == last_request["id"] ? last_receipt : Json(nullptr)}};
    if (!response["receipt"].is_null() && state.value("available", false)) {
      auto& observation = response["state"]["edit_reuse"]["fg_observation"];
      if (!observation["events"].empty() && response.dump().size() > dev_control_pipe::internal::MAX_FRAME_BYTES) {
        observation["events"] = Json::array();
        observation["events_in_status_without_receipt"] = true;
      }
    }
    return response;
  }
  if (*operation != "set" && *operation != "adaptive_feature_experiment"
      && *operation != "bridge_adaptive_experiment" && *operation != "edit_reuse_adaptive_experiment"
      && *operation != "edit_reuse_fg_experiment"
      && *operation != "reset_nr"
      && !compact_operation
      && *operation != "inline_restore_roi") {
    return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "invalid_operation"}};
  }
  if (last_request.is_object() && last_request["id"] == *id) {
    if (request == last_request) return last_receipt;
    if (compact_operation) {
      return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "request_id_reused"},
          {"state", ProcessIdentityState()}};
    }
    return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "request_id_reused"}};
  }
  Json response{{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "invalid_setting"},
      {"message", ""}, {"changes", Json::object()}};
  if (*operation == "reset_nr") {
    response["configuration_generation_before"] = configuration_generation.load();
  }
  const auto finish = [&]() {
    if (*operation == "reset_nr") {
      response["configuration_generation_after"] = configuration_generation.load();
    }
    if (compact_operation) {
      response["state"] = ProcessIdentityState();
      if (*operation == "profile_slot") response["profile"] = ProfileStatus();
    } else {
      response["state"] = Snapshot();
      if (response["state"].value("available", false)) {
        if (*operation == "set" && request.contains("key") && request["key"].is_string()) {
          const auto& key = request["key"].get_ref<const std::string&>();
          if (IsReceiptOnlySetting(key)) {
            response["state"]["settings"][key] = preset_ui::ReadSetting(key);
          }
        }
        // Status can contain both the current state and this cached receipt.
        // Keep bounded events in the current status, rather than duplicating
        // them into every mutation receipt under the same 64 KiB pipe limit.
        auto& observed = response["state"]["edit_reuse"]["fg_observation"];
        observed["events"] = Json::array();
        observed["events_in_status_only"] = true;
        response["state"]["edit_reuse"].erase("native_evaluate");
      }
      response["identity"] = response["state"].value("identity", Json(nullptr));
    }
    last_request = request;
    last_receipt = response;
    Log(reshade::log::level::info, NR_NEXUS_NAME " development control: id=" + id->get<std::string>()
        + " status=" + response["status"].get<std::string>() + " reason=" + response["reason"].get<std::string>());
    return response;
  };
  if (pending_fg_setting && pending_fg_setting->request["id"] == *id) {
    if (pending_fg_setting->request != request) {
      return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "request_id_reused"}};
    }
    if (!pending_fg_setting->saved->has_value()) return {{"status", "awaiting_configuration_receipt"}};
    const bool applied = **pending_fg_setting->saved
        && preset_ui::ReadSetting(request["key"].get<std::string>()) == request["value"];
    response = std::move(pending_fg_setting->response);
    pending_fg_setting.reset();
    response["ok"] = applied;
    response["status"] = applied ? "applied" : "rejected";
    response["reason"] = applied ? "configuration_committed" : "configuration_rejected";
    return finish();
  }
  if (fg_observation_operation) {
    response["reason"] = "invalid_fg_observation_action";
    if (request.size() != 3 || (fg_observation_action != "arm" && fg_observation_action != "stop")) return finish();
    if (fg_observation_action == "arm") {
      response["request_generation"] = edit_fg_observation::Arm();
    } else {
      edit_fg_observation::Stop("requested_stop");
    }
    response.update({{"ok", true}, {"status", "accepted"}, {"reason", "fg_observation_request_accepted"}});
    return finish();
  }
  const bool configuration_busy = shutting_down.load() || slider_pending != nullptr || stage_edit::pending || resolution_edit::pending
      || stage_edit_request.setting != nullptr || !resolution_edit_request.empty() || profile_ui::Busy()
      || profile_ui::pending_action != profile_ui::Action::NONE || preset_ui::manager_geometry.was_open;
  if (*operation == "profile_slot") {
    namespace profile = profile_ui;
    response["reason"] = "invalid_profile_request";
    const auto slot = request.find("slot");
    const auto action = request.value("action", Json(nullptr));
    const bool restore = action == "restore";
    const bool confirm = request.contains("confirm");
    if ((!restore && action != "switch") || (confirm && !restore) || request.size() != (confirm ? 5 : 4)
        || slot == request.end() || !slot->is_number_unsigned() || *slot < 1u || *slot > (restore ? 3u : 6u)) return finish();
    if (!IsolatedProfileStorage()) {
      response["reason"] = "profile_not_isolated";
      return finish();
    }
    const int index = slot->get<int>() - 1;
    const bool manager_busy = [] {
      std::shared_lock lock(preset_ui::worker.mutex);
      return preset_ui::worker.busy || preset_ui::worker.ready;
    }();
    if (configuration_busy || manager_busy || hud_overlay_open.load() || hotkey_capture_target.load() != 0
        || FgConfigurationPending() || profile::dirty || profile::first_install.pending || profile::Resetting()
        || profile::slot_task != profile::SlotTask::NONE || (profile::interaction_busy && profile::interaction_busy())) {
      response["reason"] = "configuration_busy";
      return finish();
    }
    if (!frame_runtime || !profile::ResetWritable() || profile::save_failed || profile::reset.recovery_failed) {
      response["reason"] = "profile_unavailable";
      return finish();
    }
    const auto& target = profile::state.slots[index];
    if (!target.populated || (index >= 3 && target.snapshot.empty())) {
      response["reason"] = "empty_slot";
      return finish();
    }
    if (restore) {
      if (!profile::HasOverrides(target)) {
        response.update({{"ok", true}, {"status", "unchanged"}, {"reason", "official_defaults"}});
        return finish();
      }
      // Mirror the player's destructive confirmation, bound to this Slot and its saved revision.
      const Json changes{{"restore_official_slot", *slot}, {"serial", profile::serial}, {"revision", profile::state.revision}};
      const auto identity = Identity();
      if (!confirm) {
        response.update({{"status", "confirmation_required"}, {"reason", "confirmation_required"},
                         {"identity", identity}, {"changes", changes}});
        return finish();
      }
      if (request["confirm"] != Json{{"identity", identity}, {"changes", changes}}) {
        response["reason"] = "proposal_changed";
        return finish();
      }
    }
    const auto serial = profile::serial;
    response["serial_before"] = serial;
    response["revision_before"] = profile::state.revision;
    const auto profile_action = restore ? profile::Action::RESTORE : profile::Action::SWITCH;
    profile::Request(profile_action, index, frame_runtime);
    const bool accepted = profile::applying || profile::pending_action == profile_action || profile::serial != serial;
    response.update({{"ok", accepted}, {"status", accepted ? "accepted" : "rejected"},
                     {"reason", accepted ? "profile_requested" : "profile_rejected"}});
    return finish();
  }
  if (frayxel_roi_operation) {
    response["reason"] = "invalid_frayxel_roi_request";
    const auto capture = request.find("capture_id"), x = request.find("x"), y = request.find("y");
    if (request.size() != 6 || request.value("action", Json(nullptr)) != "arm"
        || capture == request.end() || !capture->is_number_unsigned() || *capture == 0
        || x == request.end() || !x->is_number_unsigned() || *x > UINT32_MAX
        || y == request.end() || !y->is_number_unsigned() || *y > UINT32_MAX) return finish();
    if (configuration_busy) {
      response["reason"] = "configuration_busy";
      return finish();
    }
    // Standalone Frayxel Stream is compiled into this add-on via
    // standalone_dlss_mfg.hpp. Its request state must be armed in this
    // image, not in the separate temporal frontend module.
    const bool armed = temporal_backend::frayxel::roi::Arm(
        capture->get<uint64_t>(), x->get<uint32_t>(), y->get<uint32_t>());
    response.update({{"ok", armed}, {"status", armed ? "armed" : "rejected"},
        {"reason", armed ? "waiting_for_complete_hdr_frayxel_batch" : "trace_inactive_no_unique_owner_or_capture_busy"},
        {"capture_id", *capture}, {"width", 64}, {"height", 64}});
    return finish();
  }
  if (sr_marker_operation) {
    const auto& action = sr_action;
    if (action == "video_capture" || action == "hdr_capture" || action == "hdr_measure") {
      const auto kind = (action == "video_capture" ? CaptureKind::VIDEO
                         : action == "hdr_capture" ? CaptureKind::HDR_CAPTURE : CaptureKind::HDR_MEASURE);
      const auto directory = request.find("output_directory");
      response["reason"] = "invalid_video_request";
      if (request.size() == 4 && directory != request.end() && directory->is_string()) {
        const auto& utf8 = directory->get_ref<const std::string&>();
        const auto error = video_capture::Start(std::filesystem::path(std::u8string(utf8.begin(), utf8.end())), kind);
        if (error != nullptr) {
          response["reason"] = error;
        } else {
          response.update({{"ok", true}, {"status", "accepted"}, {"reason", action.get<std::string>() + "_requested"}});
        }
      }
      response["capture"] = video_snapshot(kind);
      return finish();
    }
    const auto stage = request.value("stage", Json(nullptr));
    const bool observing = action == "status";
    response["state"] = ProcessIdentityState();
    response["reason"] = "invalid_sr_marker_request";
    const auto coordinate = [&](const char* key) {
      const auto value = request.find(key);
      return value != request.end() && value->is_number_unsigned() && *value <= UINT32_MAX;
    };
    std::optional<fg_output_marker::Region> origin;
    const auto scale = request.find("linear_white_scale");
    const double white_scale = scale == request.end() ? 1.0 : (scale->is_number() ? scale->get<double>() : 0.0);
    const auto arm_fields = request.size() - (scale != request.end());
    if (arm_fields == 6 && coordinate("x") && coordinate("y")) {
      origin = fg_output_marker::Region{.x = request["x"].get<uint32_t>(), .y = request["y"].get<uint32_t>()};
    }
    const bool valid = action == "arm"
        ? (arm_fields == 4 || origin.has_value()) && (stage == "sr" || stage == "nr")
            && white_scale >= 1.0 / 4096.0 && white_scale <= 1.0
        : request.size() == 3 && (observing || action == "stop");
    if (!valid) {
      if (observing) return response;
      return finish();
    }
    {
      RuntimeTryLock lock(runtime_mutex);
      if (!lock.owns_lock()) {
        response["reason"] = "runtime_busy";
      } else {
        auto& marker = sr_output_marker;
        auto& window = marker.window;
        const auto now = SteadyNowNs();
        if (window.enabled && (now < window.armed_ns || now - window.armed_ns >= window.MAX_DURATION_NS)) {
          window.Stop("time_limit");
        }
        const auto status = sr::Snapshot();
        const auto driver = sr::DriverSnapshot();
        const bool direct11 = status.api == sr::Api::DX11 && stage == "sr";
        const bool present_nr = status.api != sr::Api::VULKAN && stage == "nr"
            && hook_point.load() == kHookPresent && EffectiveIndependentFgEnabled();
        if (observing) {
          response.update({{"ok", true}, {"status", "observed"}, {"reason", "sr_status"}});
        } else if (action == "stop") {
          if (window.enabled) {
            window.Stop("explicit_stop");
          }
          response.update({{"ok", true}, {"status", "stopped"}, {"reason", "marker_stopped"}});
        } else if (configuration_busy || window.enabled || (fg_output_marker_window.enabled
            && now - fg_output_marker_window.armed_ns < fg_output_marker_window.MAX_DURATION_NS)) {
          response["reason"] = "configuration_or_marker_busy";
        } else if (!status.active || status.token == 0) {
          response["reason"] = "no_active_sr";
        } else if (!direct11 && (!enabled.load() || stack_passes.load() != 1
                   || (hook_point.load() != kHookUpscaled && !present_nr))) {
          response["reason"] = "requires_single_upscaled_or_independent_present_nr";
        } else if (!present_nr && origin && !origin->Fits(status.output_width, status.output_height)) {
          response["reason"] = "marker_out_of_bounds";
        } else {
          marker.Arm(status, stage == "nr", now, origin, static_cast<float>(white_scale));
          response.update({{"ok", true}, {"status", "armed"}, {"reason", "marker_requested"}});
        }
        const auto source_name = [](sr::Source source) {
          switch (source) {
            case sr::Source::FFX: return "FSR";
            case sr::Source::XESS: return "XeSS";
            case sr::Source::TEMPORAL: return "Scene Feed";
            default: return "DLSS";
          }
        };
        const auto provider_counts = [](const sr::ProviderCounters& counters) {
          return Json{{"installed", counters.installed.load()}, {"created", counters.created.load()},
              {"calls", counters.calls.load()},
              {"forwarded", counters.forwarded.load()}, {"attempted", counters.attempted.load()},
              {"replaced", counters.replaced.load()}, {"failed", counters.failed.load()},
              {"unknown_context", counters.unknown_context.load()}, {"invalid_input", counters.invalid_input.load()}};
        };
        const auto& ffx = sr::ffx::internal::hooks.counters;
        response["ffx"] = provider_counts(ffx);
        response["ffx"].update({{"seen_create", ffx.seen_create.load()}, {"seen_dispatch", ffx.seen_dispatch.load()},
            {"last_create_type", ffx.last_create_type.load()}, {"last_dispatch_type", ffx.last_dispatch_type.load()}});
        const auto& fsr2 = sr::fsr2::internal::hooks.counters;
        const auto& diagnostics = sr::fsr2::diagnostics;
        response["fsr2"] = provider_counts(fsr2);
        response["fsr2"].update({{"seen_create", fsr2.seen_create.load()}, {"seen_dispatch", fsr2.seen_dispatch.load()},
            {"last_flags", fsr2.last_create_type.load()}, {"resource_stride", fsr2.last_dispatch_type.load()},
            {"dx12_interfaces", diagnostics.dx12_interfaces.load()}, {"compact_contexts", diagnostics.compact_contexts.load()},
            {"dx11_interfaces", sr::fsr2::dx11::internal::backends.counters.created.load()},
            {"vk_interfaces", sr::fsr2::vk::internal::backends.counters.created.load()},
            {"raw_delta", diagnostics.raw_delta.load()}, {"frame_ms", diagnostics.frame_ms.load()},
            {"named_contexts", diagnostics.named_contexts.load()}, {"unmatched_backends", diagnostics.unmatched_backends.load()},
            {"unknown_layouts", diagnostics.unknown_layouts.load()}, {"callbacks_in_module", diagnostics.callbacks_in_module.load()},
            {"render_width", diagnostics.render_width.load()}, {"render_height", diagnostics.render_height.load()},
            {"jitter_x", diagnostics.jitter_x.load()}, {"jitter_y", diagnostics.jitter_y.load()}});
        response["xess"] = provider_counts(sr::xess::internal::hooks.counters);
        response["xess_vk"] = provider_counts(sr::xess::vk::internal::hooks.counters);
        const auto vk = sr::vk_runtime::dev::Snapshot();
        const auto rejection = [&](const sr::vk_runtime::dev::Rejection& value) {
          return Json{{"reason", value.reason ? value.reason : ""}, {"source", source_name(value.source)},
                      {"count", value.count}, {"sdk", value.sdk}, {"render", {value.width, value.height}},
                      {"output", {value.output_width, value.output_height}}, {"input", value.input},
                      {"aspects", value.aspects}, {"view_aspects", value.view_aspects},
                      {"format", value.format}, {"actual_format", value.actual_format},
                      {"layout", value.layout}, {"tracked_layout", value.tracked_layout}};
        };
        auto& rejected = response["vk_rejections"];
        rejected = {{"sites", Json::array()}};
        if (vk.count) rejected["last"] = rejection(vk.last);
        for (size_t i = 0; i < vk.count; ++i) rejected["sites"].push_back(rejection(vk.sites[i]));
        response["fsr3_dx11"] = {
            {"interfaces", sr::fsr3::dx11::internal::backends.counters.created.load()},
            {"combined", provider_counts(sr::fsr3::dx11::internal::Provider<true>::hooks.counters)},
            {"upscaler", provider_counts(sr::fsr3::dx11::internal::Provider<false>::hooks.counters)}};
        const auto extent = [](sr::RenderExtent size) {
          return Json{{"width", size.width}, {"height", size.height}};
        };
        const auto query_status = [&](const sr::QueryStatus& query) {
          return Json{
              {"size_queries", query.size_queries}, {"ratio_queries", query.ratio_queries},
              {"size_mode", query.size_mode}, {"ratio_mode", query.ratio_mode},
              {"size_basis_points", query.size_basis_points}, {"ratio_basis_points", query.ratio_basis_points},
              {"size_unified", query.size_unified}, {"ratio_unified", query.ratio_unified},
              {"output", extent(query.output)}, {"original", extent(query.original)}, {"returned", extent(query.returned)},
              {"minimum", extent(query.minimum)}, {"maximum", extent(query.maximum)},
              {"original_ratio", query.original_ratio}, {"returned_ratio", query.returned_ratio}};
        };
        for (const auto source : {sr::Source::NATIVE, sr::Source::FFX, sr::Source::XESS}) {
          std::array<sr::QueryStatus, sr::GAME_MODE_COUNT> by_mode{};
          auto& summary = response["size_queries"][source_name(source)];
          summary = query_status(sr::SizeQuerySnapshot(source, &by_mode));
          // Array positions are shared GameMode values. The *_mode fields
          // retain the original SDK enums, including distinct XeSS profiles.
          auto& modes = summary["by_mode"];
          modes = Json::array();
          for (const auto& mode : by_mode) {
            modes.push_back(query_status(mode));
          }
        }
        const auto trace = sr::provider_resolution::dev::Snapshot();
        auto& discovery = response["ffx_queries"];
        discovery = {{"ratio_modes", trace.ratio_modes}, {"size_modes", trace.size_modes}, {"first", Json::array()}};
        for (size_t i = 0; i < trace.count; ++i) {
          const auto& query = trace.samples[i];
          discovery["first"].push_back({
              {"type", query.type}, {"mode", query.mode}, {"basis_points", query.basis_points},
              {"seen_create", query.seen_create}, {"calls", query.calls}, {"thread", query.thread},
              {"executable", query.executable}, {"status", query.status},
              {"output", extent(query.output)}, {"original", extent(query.original)}, {"returned", extent(query.returned)},
              {"original_ratio", query.original_ratio}, {"returned_ratio", query.returned_ratio}});
        }
        for (const auto* setting : kDlssSrSettings) {
          response["settings"][setting->key] = preset_ui::ReadSetting(setting->key);
        }
        response["settings"][kSetSceneFeed.key] = preset_ui::ReadSetting(kSetSceneFeed.key);
        const auto video = sr::video::Snapshot();
        response["video_sr"] = {
            {"state", video_capture::StateName(video.state)}, {"mode", static_cast<uint32_t>(video.mode)},
            {"input_width", video.input_width}, {"input_height", video.input_height},
            {"output_width", video.output_width}, {"output_height", video.output_height},
            {"level", video.level}, {"sdk_result", video.sdk_result},
            {"nr_motion", video.nr_motion}, {"guide_width", video.guide_width}, {"guide_height", video.guide_height},
            {"deferred_wait", video.flow_deferred},
            {"before", video.before}, {"after", video.after}, {"accepted", video.accepted}};
        const auto present_sr = sr::video::SnapshotPresentSr();
        const auto carrier_size = internal::video::ConfirmedCarrierSize(present_sr);
        response["present_sr"] = {
            {"state", video_capture::StateName(present_sr.state)},
            {"carrier", {{"size_confirmed", carrier_size.Valid()},
                         {"accepted_ns", present_sr.accepted_ns},
                         {"window", present_sr.carrier.window},
                         {"generation", present_sr.carrier.generation},
                         {"display_epoch", present_sr.carrier.display_epoch},
                         {"sequence", present_sr.carrier.sequence}}},
            {"input_width", present_sr.input_width}, {"input_height", present_sr.input_height},
            {"output_width", present_sr.output_width}, {"output_height", present_sr.output_height},
            {"quality", present_sr.level}, {"preset", present_sr.preset},
            {"motion", present_sr.sr_motion}, {"depth", present_sr.sr_depth}, {"reason", present_sr.reason},
            {"sdk_result", present_sr.sdk_result},
            {"guide_width", present_sr.guide_width}, {"guide_height", present_sr.guide_height},
            {"before", present_sr.before}, {"after", present_sr.after}, {"accepted", present_sr.accepted},
            {"restored_ui", present_sr.restored_ui}, {"clean_layer_accepted", present_sr.clean_layer_accepted},
            {"preparing", present_sr.preparing_sr}};
        const bool ngx_reported = status.active && status.ngx_preset > 0;
        response["sr"] = {
            {"token", status.token}, {"source", status.token == 0 ? "unknown" : source_name(status.source)},
            {"active", status.active}, {"pending", status.pending},
            {"api", status.token == 0 ? "unknown"
                : (status.api == sr::Api::DX12 ? "DX12" : (status.api == sr::Api::DX11 ? "DX11" : "Vulkan"))},
            {"requested", {{"enabled", status.requested.enabled}, {"preset", status.requested.preset}}},
            {"game_mode", status.game_mode == sr::GameMode::UNKNOWN ? -1 : static_cast<int>(status.game_mode)},
            {"render_confirmed", status.render_confirmed},
            {"create_preset", status.create_preset}, {"create_quality", status.create_quality},
            {"ngx_preset", ngx_reported ? status.ngx_preset : -1},
            {"ngx_preset_override", ngx_reported && status.ngx_preset_override},
            {"render_width", status.render_width}, {"render_height", status.render_height},
            {"output_width", status.output_width}, {"output_height", status.output_height},
            {"creates", status.creates}, {"evaluations", status.evaluations}, {"successes", status.successes},
            {"last_result", status.last_result}};
        const auto& runtime = status.runtime;
        response["sr"]["runtime"] = {
            {"available", status.active && static_cast<bool>(runtime)}, {"major", runtime.major},
            {"minor", runtime.minor}, {"patch", runtime.patch}, {"revision", runtime.revision},
            {"evidence", static_cast<unsigned>(runtime.evidence)}};
        response["driver"] = {
            {"available", driver.available}, {"evaluated", driver.evaluated}, {"ambiguous", driver.ambiguous},
            {"dll_loaded", driver.dll_loaded}, {"dll_selected", driver.dll_selected},
            {"failed", driver.failed}, {"preset_overridden", driver.preset_overridden},
            {"quality_overridden", driver.quality_overridden}, {"ratio_overridden", driver.ratio_overridden},
            {"dlaa_overridden", driver.dlaa_overridden}, {"preset", driver.preset}, {"quality", driver.quality},
            {"reported_preset", driver.reported_preset}, {"reported_mode", driver.reported_mode},
            {"reported_ratio", driver.reported_ratio},
            {"ratio", driver.ratio}, {"sr_mask", driver.sr_mask}, {"rr_mask", driver.rr_mask}, {"result", driver.result}};
        const auto& upscaled = stage_telemetry[static_cast<size_t>(stage_plan::Stage::UPSCALED)];
        response["upscaled_nr"] = {{"groups", upscaled.groups}, {"evaluations", upscaled.evaluates},
            {"accepted", upscaled.accepted}, {"skipped", upscaled.skipped}};
        const auto roi = marker.Region();
        response["marker"] = {
            {"request_generation", window.request_generation}, {"enabled", window.enabled}, {"bound", window.bound},
            {"stopped", window.stopped}, {"reason", window.reason}, {"stage", marker.after_nr ? "nr" : "sr"},
            {"api", marker.token == 0 ? "unknown"
                : (marker.api == sr::Api::DX12 ? "DX12" : (marker.api == sr::Api::DX11 ? "DX11" : "Vulkan"))},
            {"present_nr", marker.at_present}, {"application_color", marker.application_color},
            {"format", static_cast<uint32_t>(marker.format)}, {"hdr_mode", marker.encoding},
            {"linear_white_scale", marker.linear_white_scale},
            {"sr_capture", marker.capture}, {"epoch", marker.epoch}, {"temporal_sequence", marker.temporal_sequence},
            {"source", marker.token == 0 ? "unknown" : source_name(marker.source)}, {"token", marker.token},
            {"source_generation", window.binding.source_generation}, {"configuration", marker.configuration},
            {"recorded", window.recorded}, {"first_sequence", window.first_sequence}, {"last_sequence", window.last_sequence},
            {"sample_sequence", marker.sequence}, {"output", marker.output}, {"width", marker.width}, {"height", marker.height},
            {"roi", roi.Fits(marker.width, marker.height) ? Json{{"x", roi.x}, {"y", roi.y},
                {"width", roi.width}, {"height", roi.height}} : Json(nullptr)},
            {"sr_motion", marker.sr_motion}, {"sr_depth", marker.sr_depth}, {"nr_motion", marker.nr_motion}, {"nr_depth", marker.nr_depth},
            {"nr_evaluations", marker.evaluations}, {"nr_accepted", marker.accepted}, {"native_pairs", marker.native_pairs},
            {"nr_copies", marker.copies}, {"bridge_copies", marker.bridge_copies}, {"evidence", "calls_and_recording_only"}};
      }
    }
    if (observing) return response;
    return finish();
  }
  if (handoff_capture_operation) {
    const auto action = request.value("action", Json(nullptr));
    const auto capture_id = request.find("capture_id");
    response["reason"] = "invalid_capture_request";
    if (capture_id == request.end() || !capture_id->is_string()) return finish();
    const auto& name = capture_id->get_ref<const std::string&>();
    if (action == "stop") {
      const bool stopped = present_handoff_capture::Stop(name);
      response["ok"] = stopped;
      response["status"] = (stopped ? "stopping" : "rejected");
      response["reason"] = (stopped ? "explicit_stop" : "capture_not_active");
    } else if (action == "arm") {
      const auto directory = request.find("run_directory");
      const auto start_on_real_guides = request.value("start_on_real_guides", Json(false));
      if (directory == request.end() || !directory->is_string() || !start_on_real_guides.is_boolean()) return finish();
      if (shutting_down.load()) {
        response["reason"] = "shutting_down";
      } else {
        const auto& path = directory->get_ref<const std::string&>();
        try {
          const std::string_view reason = present_handoff_capture::Arm(
              std::filesystem::path(std::u8string(path.begin(), path.end())), name, start_on_real_guides.get<bool>());
          response["ok"] = (reason == "queued");
          response["status"] = (reason == "queued" ? "queued" : "rejected");
          response["reason"] = reason;
        } catch (...) {
          response["reason"] = "capture_arm_failed";
        }
      }
    }
    response["capture"] = present_handoff_capture::Status();
    return finish();
  }
  if (benchmark_operation) {
    namespace benchmark = control_mask_capture::benchmark;
    const auto action = request.value("action", Json(nullptr));
    const auto environment = [] {
      const auto xefg = fg::xefg::QueryEnabledContext();
      int64_t xefg_last_proxy_present_ns = 0;
      {
        // ObserveXeFG runs at the real proxy Present return, even on a failed or OFF status.
        std::shared_lock lock(output_framerate::internal::state.mutex);
        xefg_last_proxy_present_ns = output_framerate::internal::state.xefg_ns;
      }
      return Json{{"sampled_ns", SteadyNowNs()}, {"native_fg_calls", benchmark::native_fg_calls.load()},
          {"native_fg_successes", benchmark::native_fg_successes.load()},
          {"native_fg_declaration", static_cast<uint32_t>(native_fg_declaration.load())},
          {"native_fg_owns", native_fg_owns.load()}, {"xefg_enabled", fg::xefg::Enabled()},
          {"xefg_owns", fg::xefg::OwnsStream()}, {"xefg_context", xefg.context_identity},
          {"xefg_context_state", xefg.reason}, {"xefg_nr_submissions", fg::xefg::SubmittedFrames()},
          {"xefg_last_proxy_present_ns", xefg_last_proxy_present_ns}};
    };
    const auto settings = [] {
      auto captured = preset_ui::Capture(presets::Scope::FULL, Json::object()).settings;
      captured["NeuralUplift"] = enabled.load();
      captured["NREditReuse"] = edit_reuse_enabled.load();
      return captured;
    };
    response["reason"] = "invalid_benchmark_request";
    bool applied = false;
    if (action == "arm") {
      const auto frames = request.find("max_frames");
      const auto seconds = request.find("seconds");
      if (frames == request.end() || seconds == request.end() || !frames->is_number_unsigned()
          || !seconds->is_number_unsigned() || *frames < 1 || *frames > 8192 || *seconds < 1 || *seconds > 180) return finish();
      if (configuration_busy || !gpu_timers_enabled.load() || !queue_tracking_active.load()) {
        response["reason"] = configuration_busy ? "configuration_busy" : "requires_gpu_timers_and_queue_tracking";
        return finish();
      }
      applied = benchmark::Arm(frames->get<uint32_t>(), seconds->get<uint32_t>(), environment(), settings());
    } else if (action == "mark") {
      const auto label = request.find("label");
      if (label == request.end() || !label->is_string()) return finish();
      const auto& value = label->get_ref<const std::string&>();
      if (value.empty() || value.size() > 32 || !std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return std::isalnum(c) || c == '-' || c == '_';
          })) return finish();
      applied = benchmark::Mark(value, environment(), settings());
    } else if (action == "stop") {
      applied = benchmark::Stop("requested_stop", environment());
    } else {
      return finish();
    }
    response.update({{"ok", applied}, {"status", applied ? "accepted" : "rejected"},
        {"reason", applied ? "benchmark_request_accepted" : "benchmark_state_conflict"}, {"capture", benchmark::Status()}});
    return finish();
  }
  if (*operation == "reset_nr") {
    response["reason"] = "invalid_reset_request";
    if (request.size() != 2) return finish();
    if (configuration_busy) {
      response["reason"] = "configuration_busy";
      return finish();
    }
    DWORD foreground_process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground_process);
    if (foreground_process != GetCurrentProcessId()) {
      response["reason"] = "not_foreground";
      return finish();
    }
    RecreateFeatures();
    response.update({{"ok", true}, {"status", "accepted"}, {"reason", "nr_reset_requested"},
        {"evidence", "reset_requested_not_model_or_gpu_completion"}});
    return finish();
  }
#if defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
  if (xefg_operation) {
    response["reason"] = "invalid_calibration_request";
    const auto complete = [&]() {
      response["probe"] = xefg_snapshot();
      return finish();
    };
    const auto queue = [&](xefg_present_probe::ControlAction action, const xefg_present_probe::Target& target,
                           bool tag_enabled = false, uint32_t samples = 0, uint32_t duration_ms = 0) {
      const auto job_id = xefg_present_probe::QueueControl(id->get_ref<const std::string&>(), action, target,
          tag_enabled, samples, duration_ms);
      if (job_id == 0) {
        response.update({{"ok", false}, {"status", "blocked"}, {"reason", "control_busy_or_stopped"}});
        return false;
      }
      const bool scheduled = screenshot::ScheduleXefgControl();
      const auto control = xefg_present_probe::CopyControl();
      const bool entered = control.cancel_requested && control.sdk_entered && !control.finished;
      response.update({{"ok", scheduled && !entered}, {"status", scheduled && !entered ? "queued" : "blocked"},
          {"job_id", job_id}, {"reason", !scheduled ? "worker_unavailable" : entered ? "sdk_call_in_flight" : "control_job_queued"}});
      return scheduled && !entered;
    };
    const auto action = request.value("action", Json(nullptr));
    if (action == "poll" || action == "stop") {
      const auto current = xefg_present_probe::CopyCalibration();
      const auto control = xefg_present_probe::CopyControl();
      const auto target = (xefg_present_probe::ControlBusy(control) ? control.target : current.target);
      if (!request.contains("init_serial") || !request["init_serial"].is_number_unsigned()
          || target.init_serial == 0 || request["init_serial"].get<uint64_t>() != target.init_serial) return complete();
      if (action == "stop") {
        screenshot::CancelXefgCapture("explicit_async_stop");
      }
      queue(action == "stop" ? xefg_present_probe::ControlAction::STOP : xefg_present_probe::ControlAction::POLL, target);
      return complete();
    }
    if (action != "baseline" && action != "arm") return complete();
    const auto object = request.find("target");
    if (object == request.end() || !object->is_object()) return complete();
    for (const char* key : {"slot", "module", "handle", "init_serial", "context", "context_generation", "buffer_generation"}) {
      const auto value = object->find(key);
      if (value == object->end() || !value->is_number_unsigned()) return complete();
    }
    if ((*object)["slot"] > 1) return complete();
    const xefg_present_probe::Target target{.slot = (*object)["slot"].get<uint32_t>(),
        .module = (*object)["module"].get<uintptr_t>(), .handle = (*object)["handle"].get<uintptr_t>(),
        .init_serial = (*object)["init_serial"].get<uint64_t>(), .context = (*object)["context"].get<uintptr_t>(),
        .context_generation = (*object)["context_generation"].get<uint64_t>(), .buffer_generation = (*object)["buffer_generation"].get<uint64_t>()};
    if (xefg_present_probe::ControlBusy(xefg_present_probe::CopyControl())) {
      response["reason"] = "control_busy";
      return complete();
    }
    if (configuration_busy || enabled.load() || !disabled_resources_released.load() || !screenshot::CopyXefgCaptureStatus().drained) {
      response["reason"] = "nr_off_and_idle_required";
      return complete();
    }
    if (action == "baseline") {
      queue(xefg_present_probe::ControlAction::BASELINE, target);
      return complete();
    }
    if (!request.contains("tag_enabled") || !request["tag_enabled"].is_boolean()
        || !request.contains("samples") || !request["samples"].is_number_unsigned()
        || request["samples"] < 1 || request["samples"] > xefg_present_probe::kMaxSamplesPerWindow
        || !request.contains("duration_ms") || !request["duration_ms"].is_number_unsigned()
        || request["duration_ms"] < 100 || request["duration_ms"] > 3000
        || !request.contains("output_directory") || !request["output_directory"].is_string()
        || !request.contains("capture_id") || !request["capture_id"].is_string()) return complete();
    std::array<screenshot::CaptureRect, 2> rois{};
    size_t index = 0;
    for (const char* name : {"nr_roi", "sdk_roi"}) {
      const auto roi = request.find(name);
      if (roi == request.end() || !roi->is_object()) return complete();
      for (const char* key : {"x", "y", "width", "height"}) {
        if (!roi->contains(key) || !(*roi)[key].is_number_unsigned() || (*roi)[key] > UINT32_MAX) return complete();
      }
      rois[index++] = {.x = (*roi)["x"].get<uint32_t>(), .y = (*roi)["y"].get<uint32_t>(),
          .width = (*roi)["width"].get<uint32_t>(), .height = (*roi)["height"].get<uint32_t>()};
    }
    const auto& directory = request["output_directory"].get_ref<const std::string&>();
    if (!screenshot::RequestXefgCapture(std::filesystem::path(std::u8string(directory.begin(), directory.end())),
        request["capture_id"].get_ref<const std::string&>(), rois, present_generation)) return complete();
    xefg_present_probe::ConfigureCapture({.prepare = screenshot::PrepareXefgPresent, .returned = screenshot::ReturnXefgPresent,
        .install = +[](ID3D12CommandQueue* queue, ID3D12GraphicsCommandList* list) {
          return InstallCommandListStateHooks(list) && InstallQueueCompletionHooks(queue) && queue_tracking_active.load();
        }, .cancel = screenshot::CancelXefgCapture, .ready = screenshot::ReserveXefgRecording, .release = screenshot::ReleaseXefgRecording});
    if (!queue(xefg_present_probe::ControlAction::ARM, target, request["tag_enabled"].get<bool>(),
        request["samples"].get<uint32_t>(), request["duration_ms"].get<uint32_t>())) {
      screenshot::CancelXefgCapture("control_queue_rejected");
    }
    return complete();
  }
#endif
  if (hdr_roi_operation) {
    response["reason"] = "invalid_hdr_roi_request";
    const auto input = request.find("roi");
    if (request.value("action", Json(nullptr)) != "arm" || request.size() != 4
        || input == request.end() || !input->is_object() || input->size() != 4) return finish();
    for (const char* key : {"x", "y", "width", "height"}) {
      const auto value = input->find(key);
      if (value == input->end() || !value->is_number_integer() || *value < 0 || *value > UINT32_MAX) return finish();
    }
    const screenshot::CaptureRect roi{.x = (*input)["x"].get<uint32_t>(), .y = (*input)["y"].get<uint32_t>(),
        .width = (*input)["width"].get<uint32_t>(), .height = (*input)["height"].get<uint32_t>()};
    if (!screenshot::internal::ValidHdrRoi(roi)) {
      response["reason"] = "invalid_hdr_roi";
      return finish();
    }
    if (configuration_busy) {
      response["reason"] = "configuration_busy";
      return finish();
    }
    std::filesystem::path base;
    try {
      base = renodx::utils::path::GetReShadeBasePath().lexically_normal();
      if (!base.is_absolute() || _wcsicmp(base.root_name().c_str(), L"D:") != 0
          || std::none_of(base.begin(), base.end(), [](const auto& part) { return part == L"tmp"; })) {
        response["reason"] = "invalid_hdr_capture_output_base";
        return finish();
      }
    } catch (...) {
      response["reason"] = "invalid_hdr_capture_output_base";
      return finish();
    }
    {
      RuntimeTryLock lock(runtime_mutex);
      if (!lock.owns_lock()) {
        response["reason"] = "runtime_busy";
      } else {
        const auto now = SteadyNowNs();
        const auto last_present = last_present_steady_ns.load();
        const auto width = last_output_width.load();
        const auto height = last_output_height.load();
        if (!enabled.load() || !present_hdr_pedestal_active.load() || last_present <= 0
            || last_present > now || now - last_present >= kPresentStarvationNs || width == 0 || height == 0) {
          response["reason"] = "hdr_present_unavailable";
        } else if (roi.x >= width || roi.y >= height
            || roi.width > width - roi.x || roi.height > height - roi.y) {
          response["reason"] = "hdr_roi_outside_present";
        } else if (const auto* reason = screenshot::RequestHdrSample({
                       .mode = screenshot::HdrCaptureMode::MODEL_TRACE, .roi = roi,
                       .dev_request_id = id->get<std::string>(), .dev_output_base = std::move(base)})) {
          response["reason"] = reason;
        } else {
          response.update({{"ok", true}, {"status", "armed"}, {"reason", "waiting_for_final_hdr_present"}});
        }
      }
    }
    response["capture"] = hdr_roi_snapshot();
    return finish();
  }
  if (consumer_operation) {
    response["reason"] = "invalid_consumer_request";
    const auto directory = request.find("output_directory");
    const auto capture_id = request.find("capture_id");
    const auto roi = request.find("roi");
    if (request.value("action", Json(nullptr)) != "arm"
        || directory == request.end() || !directory->is_string()
        || capture_id == request.end() || !capture_id->is_string() || roi == request.end() || !roi->is_object()) return finish();
    for (const char* key : {"x", "y", "width", "height"}) {
      const auto value = roi->find(key);
      if (value == roi->end() || !value->is_number_integer() || *value < 0 || *value > UINT32_MAX) return finish();
    }
    if (configuration_busy) {
      response["reason"] = "configuration_busy";
      return finish();
    }
    EditReuseFgEnvironment receiver;
    bool route_ready = false;
    {
      RuntimeTryLock lock(runtime_mutex);
      if (!lock.owns_lock()) {
        response["reason"] = "runtime_busy";
      } else {
        receiver = ReadNativeFgConsumerRegistrationLocked();
        route_ready = enabled.load() && hook_point.load() == kHookUpscaled && receiver.available;
        response["reason"] = "native_consumer_route_unavailable";
      }
    }
    if (route_ready) {
      try {
        const auto& utf8_directory = directory->get_ref<const std::string&>();
        std::string reason;
        const bool armed = screenshot::RequestFgConsumerCapture(
            std::filesystem::path(std::u8string(utf8_directory.begin(), utf8_directory.end())),
            capture_id->get_ref<const std::string&>(),
            {.x = (*roi)["x"].get<uint32_t>(), .y = (*roi)["y"].get<uint32_t>(),
                .width = (*roi)["width"].get<uint32_t>(), .height = (*roi)["height"].get<uint32_t>()}, &reason);
        response["ok"] = armed;
        response["status"] = (armed ? "armed" : "rejected");
        response["reason"] = reason;
        if (armed) {
          response["native_receiver"] = {{"feature_handle", receiver.context}, {"generation", receiver.generation},
              {"evidence", "registered_native_feature_waiting_for_actual_consumer"}};
        }
      } catch (...) {
        response["reason"] = "invalid_consumer_request";
      }
    }
    response["capture"] = consumer_snapshot();
    return finish();
  }
  if (marker_operation) {
    const auto action = request.find("action");
    response["reason"] = "invalid_marker_action";
    if (action == request.end() || !action->is_string() || (*action != "arm" && *action != "stop")) return finish();
    const auto marker_mode = request.value("mode", Json("x2"));
    if (marker_mode != "x2" && marker_mode != "foveated") return finish();
    const bool spatial = marker_mode == "foveated";
    {
      RuntimeTryLock lock(runtime_mutex);
      if (!lock.owns_lock()) {
        response["reason"] = "runtime_busy";
      } else {
        if (*action == "stop") {
          fg_output_marker_window.Stop("explicit_stop");
          response.update({{"ok", true}, {"status", "stopped"}, {"reason", "marker_stopped"}});
        } else if (configuration_busy || (sr_output_marker.window.enabled
            && SteadyNowNs() - sr_output_marker.window.armed_ns < sr_output_marker.window.MAX_DURATION_NS)) {
          response["reason"] = "configuration_busy";
        } else if (!enabled.load() || (spatial
            ? (!nr_foveated_enabled.load() || edit_reuse_enabled.load()) : !edit_reuse_enabled.load())) {
          response["reason"] = (spatial ? "foveated_nr_not_running" : "nr_x2_not_running");
        } else {
          const auto environment = (spatial ? ReadNativeFgConsumerRegistrationLocked() : ReadEditReuseFgEnvironmentLocked());
          const bool native_upscaled = environment.provider == 1 && hook_point.load() == kHookUpscaled;
          const bool route = (spatial ? native_upscaled && stack_passes.load() == 1
              : ((native_upscaled && edit_reuse_fg_experiment.load())
                  || (environment.provider == 2 && hook_point.load() == kHookPresent)));
          if (!environment.available || !route) {
            response["reason"] = "marker_route_unavailable";
          } else {
            fg_output_marker_window.Arm(SteadyNowNs(), spatial);
            response.update({{"ok", true}, {"status", "armed"}, {"reason", "marker_requested"}});
          }
        }
        response["marker"] = marker_snapshot();
      }
    }
    return finish();
  }
  if (*operation == "inline_restore_roi") {
    response["reason"] = "invalid_output_directory";
    const auto directory = request.find("output_directory");
    if (directory == request.end() || !directory->is_string()) return finish();
    uint32_t tail_frames = 0;
    if (const auto count = request.find("tail_frames"); count != request.end()) {
      if (!count->is_number_integer() || *count < 2 || *count > screenshot::MAX_INLINE_TAIL_FRAMES) {
        response["reason"] = "invalid_tail_frame_count";
        return finish();
      }
      tail_frames = count->get<uint32_t>();
    }
    if (configuration_busy) {
      response["reason"] = "configuration_busy";
      return finish();
    }
    std::string reason;
    try {
      const auto& utf8_directory = directory->get_ref<const std::string&>();
      const bool armed = screenshot::RequestInlineRestoreRoi(
          std::filesystem::path(std::u8string(utf8_directory.begin(), utf8_directory.end())), &reason, tail_frames);
      response["ok"] = armed;
      response["status"] = (armed ? "armed" : "rejected");
      response["reason"] = reason;
    } catch (...) {
      response["reason"] = "invalid_output_directory";
    }
    return finish();
  }
  const bool bridge_experiment = *operation == "bridge_adaptive_experiment";
  const bool fg_experiment = *operation == "edit_reuse_fg_experiment";
  const bool boolean_experiment = bridge_experiment || fg_experiment || *operation == "edit_reuse_adaptive_experiment";
  if (boolean_experiment) {
    const auto value = request.find("enabled");
    response["reason"] = "invalid_enabled";
    if (value == request.end() || !value->is_boolean()) return finish();
    response["requested"] = {{"enabled", *value}};
    if (configuration_busy) {
      response["reason"] = "configuration_busy";
      return finish();
    }
    {
      RuntimeTryLock runtime_lock(runtime_mutex);
      if (!runtime_lock.owns_lock()) {
        response["reason"] = "runtime_busy";
      } else if (enabled.load()) {
        response["reason"] = "nr_running";
      } else if (!disabled_resources_released.load()) {
        response["reason"] = "resources_not_released";
      } else {
        auto* requested_flag = &edit_reuse_adaptive_experiment;
        if (bridge_experiment) {
          requested_flag = &bridge_adaptive_experiment;
        }
        if (fg_experiment) {
          requested_flag = &edit_reuse_fg_experiment;
        }
        const bool requested = value->get<bool>();
        const bool unchanged = requested_flag->load() == requested;
        requested_flag->store(requested);
        if (fg_experiment && !unchanged) {
          edit_fg_observation::SetEnabled(requested);
          if (!requested) {
            fg_output_marker_window.Stop("fg_experiment_disabled");
          }
        }
        response["ok"] = true;
        response["status"] = unchanged ? "unchanged" : "applied";
        response["reason"] = "experiment_requested";
      }
    }
    return finish();
  }
  const bool resource_strategy_command = *operation == "adaptive_feature_experiment";
  if (!resource_strategy_command && (!request.contains("key") || !request["key"].is_string())) return finish();
  const auto entry = request.find(resource_strategy_command ? "mode" : "value");
  if (entry == request.end()) {
    if (resource_strategy_command) response["reason"] = "invalid_mode";
    return finish();
  }
  const auto key = (resource_strategy_command ? std::string(presets::ADAPTIVE_RESOURCE_STRATEGY_KEY) : request["key"].get<std::string>());
  const auto& value = *entry;
  response["requested"] = (resource_strategy_command ? Json{{"mode", value}} : Json{{"key", key}, {"value", value}});
  if (key == kSetCarrierQueueLimit.key) {
    if (!bridge::IsCarrierProcess() || !value.is_number_integer() || (value != 1 && value != 2)) {
      response["reason"] = "invalid_value";
      return finish();
    }
    const auto limit = value.get<uint32_t>();
    const bool unchanged = static_cast<uint32_t>(kSetCarrierQueueLimit.Get()) == limit;
    if (!unchanged) kSetCarrierQueueLimit.Commit(static_cast<float>(limit));
    const bool accepted = static_cast<uint32_t>(kSetCarrierQueueLimit.Get()) == limit;
    response["ok"] = accepted;
    response["status"] = accepted ? (unchanged ? "unchanged" : "applied") : "rejected";
    response["reason"] = accepted ? "configuration_committed" : "configuration_unconfirmed";
    return finish();
  }
  if (key == kSetFullscreenMode.key) {
    if (!value.is_number_integer() || value < 0 || value > bridge::FULLSCREEN_AUTO) {
      response["reason"] = "invalid_value";
      return finish();
    }
    // The source acknowledges the preference independently of later HWND and
    // physical present observations. Never block a render callback to wait.
    const bool waiting = !pending_fullscreen.is_null() && pending_fullscreen["id"] == *id;
    if (waiting && pending_fullscreen != request) {
      return {{"id", *id}, {"ok", false}, {"status", "rejected"}, {"reason", "request_id_reused"}};
    }
    const auto mode = value.get<uint32_t>();
    const bool unchanged = !waiting && static_cast<uint32_t>(kSetFullscreenMode.Get()) == mode;
    if (!waiting && !unchanged) {
      kSetFullscreenMode.Commit(static_cast<float>(mode));
      fullscreen_deadline = GetTickCount64() + 1500;
    }
    const bool accepted = static_cast<uint32_t>(kSetFullscreenMode.Get()) == mode;
    if (!accepted && bridge::IsCarrierProcess() && GetTickCount64() < fullscreen_deadline) {
      pending_fullscreen = request;
      return {{"status", "awaiting_configuration_receipt"}};
    }
    pending_fullscreen = nullptr;
    response["ok"] = accepted;
    response["status"] = accepted ? (unchanged ? "unchanged" : "applied") : "rejected";
    response["reason"] = accepted ? "configuration_committed" : "source_preference_unconfirmed";
    return finish();
  }
  const auto* setting = preset_ui::FindSetting(key);
  const auto* rule = presets::FindRule(key);
  const bool is_foveated_toggle = setting == &kSetFoveatedEnabled;
  const bool is_foveated_layout = (setting != nullptr && setting->spatial_field != nullptr);
  if (!Allowed(key) || setting == nullptr || (rule == nullptr && !is_foveated_toggle && !is_foveated_layout)) return finish();
  const bool valid_value = [&] {
    if (is_foveated_toggle) return value.is_boolean();
    if (is_foveated_layout) return value.is_number_integer() && setting->AcceptsValue(value.get<float>());
    return preset_ui::ValidateValue(*rule, value);
  }();
  if ((resource_strategy_command && !value.is_number_integer()) || !valid_value) {
    response["reason"] = (resource_strategy_command ? "invalid_mode" : "invalid_value");
    return finish();
  }
  if (configuration_busy) {
    response["reason"] = "configuration_busy";
    return finish();
  }
  if (key.starts_with("NRPass") && key != "NRPasses" && key.size() > 7
      && static_cast<uint32_t>(key[6] - '0') > stack_passes.load()) {
    response["reason"] = "inactive_pass";
    return finish();
  }
  const auto identity = Identity();
  const auto confirmation = request.find("confirm");
  if (confirmation != request.end() && (!confirmation->is_object()
          || !confirmation->contains("identity") || !confirmation->contains("changes")
          || (*confirmation)["identity"] != identity)) {
    response["reason"] = "configuration_changed";
    return finish();
  }
  Json changes{{key, value}};
  const bool unchanged = preset_ui::ReadSetting(key) == value;
  std::string error;
  bool prepared_stage = false;
  bool prepared_resolution = false;
  bool needs_confirmation = false;
  if (!unchanged && (IsStageSetting(*setting) || (setting == &kSetStackPasses && !ValidateConfigurationCapability(changes, nullptr)))) {
    prepared_stage = stage_edit::Prepare(*setting, value.get<float>());
    if (prepared_stage) {
      changes = stage_edit::changes;
      needs_confirmation = stage_edit::confirmation_required;
    } else {
      error = stage_edit::error;
      stage_edit::Cancel();
      if (setting != &kSetStackPasses) {
        response["reason"] = "configuration_unavailable";
        response["message"] = error.empty() ? FormatConfigurationCapabilityError(changes, QueryConfigurationCapability(changes)) : error;
        return finish();
      }
    }
  }
  if (!unchanged && !prepared_stage && (key == "NRPasses" || key == "NRFollowInputRes" || key == "NRResolutionScale"
          || key.ends_with("ResolutionMode") || key.ends_with("ResolutionScale"))) {
    prepared_resolution = resolution_edit::Prepare(changes);
    if (!prepared_resolution) {
      error = resolution_edit::error;
      resolution_edit::Cancel();
      response["reason"] = "configuration_unavailable";
      response["message"] = error.empty() ? FormatConfigurationCapabilityError(changes, QueryConfigurationCapability(changes)) : error;
      return finish();
    }
    changes = resolution_edit::changes;
    needs_confirmation = resolution_edit::confirmation_required;
  }
  response["changes"] = changes;
  std::shared_ptr<std::optional<bool>> fg_receipt;
  struct RestoreSubscriber {
    decltype(dev_fg_commit_receipt) previous;
    ~RestoreSubscriber() { dev_fg_commit_receipt = previous; }
  } subscriber{dev_fg_commit_receipt};
  if (fg_render_callback && fg_route_config::Groups(key)) dev_fg_commit_receipt = &fg_receipt;
  bool applied = false;
  if ((needs_confirmation && confirmation == request.end())
      || (confirmation != request.end() && (*confirmation)["changes"] != changes)) {
    stage_edit::Cancel();
    resolution_edit::Cancel();
    response["reason"] = confirmation == request.end() ? "confirmation_required" : "proposal_changed";
    response["status"] = confirmation == request.end() ? "confirmation_required" : "rejected";
    return finish();
  }
  if (prepared_stage) {
    applied = stage_edit::Confirm();
    error = stage_edit::error;
    stage_edit::Cancel();
  } else if (prepared_resolution) {
    applied = resolution_edit::Confirm();
    error = resolution_edit::error;
    resolution_edit::Cancel();
  } else if (IsSceneSetting(key)) {
    const float requested = value.is_boolean() ? static_cast<float>(value.get<bool>()) : value.get<float>();
    if (!unchanged && CanChooseSetting(*setting, requested, &error)) setting->Commit(requested);
    applied = preset_ui::ReadSetting(key) == value;
  } else if (is_foveated_toggle) {
    // The live switch uses its menu setter, not the preset compatibility filter.
    if (!unchanged) {
      setting->Commit(value.get<bool>() ? 1.f : 0.f);
    }
    applied = preset_ui::ReadSetting(key) == value;
  } else if (IsHdrSetting(key) || is_foveated_layout || setting == &kSetIndependentDxgiBackend || setting == &kSetDlssMfgModel
             || setting == &kSetFrayxelHudProtection
             || setting == &kSetXeFGInterpolations || setting == &kSetXeFGHighMultiplierPacing
             || setting == &kSetDlssMfgMultiplier || setting == &kSetDlssMfgDynamic
             || setting == &kSetDlssMfgDynamicMaximum || setting == &kSetDlssMfgDynamicTarget
             || setting == &kSetStreamlineLimiter || setting == &kSetStreamlineLimitFps
             || setting == &kSetIndependentVfgMultiplier || setting == &kSetIndependentFgOutputFps
             || setting == &kSetIndependentVfgDynamic || setting == &kSetIndependentVfgDynamicMaximum
             || setting == &kSetIndependentFgDynamicTarget
             || setting == &kSetIndependentVfgTargetLimit || setting == &kSetIndependentXeFGTargetLimit
              || setting == &kSetIndependentXeFGDynamic || setting == &kSetIndependentXeFGDynamicMaximum) {
    if (!unchanged) {
      setting->Commit(value.get<float>());
    }
    applied = preset_ui::ReadSetting(key) == value;
  } else {
    applied = preset_ui::Apply({.metadata = Json::object(), .scope = presets::Scope::FULL, .settings = changes},
        key == "NRDisableRelease" || setting == &kSetIndependentFg || IsDlssSrSetting(key), false, &error);
  }
  if (fg_receipt) {
    pending_fg_setting = PendingFgSetting{request, std::move(response), std::move(fg_receipt)};
    return {{"status", "awaiting_configuration_receipt"}};
  }
  response["ok"] = applied;
  response["status"] = applied ? (unchanged ? "unchanged" : "applied") : "rejected";
  response["reason"] = applied ? "configuration_committed" : "configuration_rejected";
  response["message"] = error;
  if (applied && key == "NeuralUplift") {
    NotifyNrOperation(enabled.load());
    EmitNrVerdict("development_control");
  }
  return finish();
}
}  // namespace dev_control
