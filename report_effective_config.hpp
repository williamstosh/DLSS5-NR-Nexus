/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
// Included inside dlssnr.hpp's internal namespace, after preset_runtime.hpp.
// The report takes owned values at the collection request, not pointers to
// mutable settings, profile state or transient SDK observations.
inline nlohmann::json CaptureReportEffectiveConfig() {
  using Json = nlohmann::json;
  std::optional<RuntimeLock> lock;
  if (!runtime_lock::State::HeldByThisThread()) lock.emplace(runtime_mutex);

  Json document = {{"schema", "renodx-dlss5-effective-config/1"},
                   {"basis", "loaded_configuration_at_collection_request_not_execution_receipt"},
                   {"captured_filetime_utc", report::capture::Now()},
                   {"owner", bridge::IsCarrierProcess() ? "carrier" : "game"},
                   {"configuration_generation", configuration_generation.load()},
                   {"profile_commit_epoch", profile_commit_epoch.load()}};
  auto& fields = document["fields"];
  fields = Json::object();
  const auto fg_raw = ReadFgRouteRaw();
  const auto add = [&](const char* key) {
    if (std::string_view(key) == "ProfileGameId" || fields.contains(key)) return;
    // RuntimeLock protects copied values only. The stored INI is read once
    // on the report worker, not through ReShade load_cache here (it may stat
    // the file on each get). FG has its own actual in-memory request owner.
    const auto raw = fg_route_config::Groups(key) ? fg_route_config::Value(fg_raw, key)
                                                  : std::optional<std::string>{};
    Json value = nullptr;
    const std::string_view name(key);
    if (name == "EnableHooks") value = !hooks_enabled.load() ? 0 : streamline_hooks_enabled.load() ? 1 : 2;
    else if (name == "DX11Source") {
      const auto source = dx11_source.load();
      value = source == kDx11SourceForeign ? "foreign" : source == kDx11SourceNative ? "native" : source == kDx11SourceOff ? "off" : "auto";
    } else if (name == "ForeignNr") value = foreign_nr_yield.load() ? "yield" : "observe";
    else value = preset_ui::ReadSetting(key);
    const auto* setting = preset_ui::FindSetting(key);
    Json fallback = nullptr;
    if (setting != nullptr) {
      if (setting->b != nullptr) {
        fallback = setting->fallback != 0.f;
      } else if (setting->IsInteger()) {
        fallback = static_cast<uint32_t>(setting->fallback);
        // Preserve unsigned bitfields and bindings exactly, not through a
        // lossy float. These two settings have specialized owner semantics.
        if (setting->u != nullptr && setting->u != &bridge::fullscreen_mode &&
            setting->u != &independent_fg_output_fps) {
          value = setting->u->load();
        }
      } else {
        fallback = setting->fallback;
      }
    }
    const char* basis = value.is_null() ? "no_live_value"
        : setting != nullptr ? "live_registered_setting" : "registered_adapter";
    fields[key] = {{"stored_request", nullptr}, {"route_request", raw ? Json(*raw) : Json(nullptr)},
                   {"live_configured", value}, {"registered_default", fallback},
                   {"basis", basis}};
  };
  // FieldRules covers custom adapters and migrated/hidden settings. The
  // registry itself is also walked, so a newly registered Setting cannot
  // vanish from support merely because it is not a transferable preset field.
  for (const auto& rule : presets::FieldRules()) add(rule.key);
  for (const auto& group : kSettingSections) {
    for (const auto* setting : group) add(setting->key);
  }
  for (const auto& setting : preset_ui::kExtraSettings) add(setting.key);
  for (const char* key : {"ProfileBalancedInitialized", "ConfigVersion", "NRPresentRestoreScopeConfigVersion",
                          "NRPresentSdrRestoreConfigVersion", "NRPresentHdrPedestalConfigVersion"}) {
    add(key);
  }

  // Only the active slot, stable public slot id and applied values. Do not
  // serialize user-defined slot names, other slots, game-id hash or storage
  // path. A selected slot is not evidence of successful model execution.
  auto& profile = document["profile"];
  profile = {{"loaded", profile_ui::loaded}, {"selected", nullptr}, {"template_version", nullptr},
             {"last_applied", Json::object()}, {"current_managed", profile_ui::SnapshotLocked()}};
  if (profile_ui::loaded && profile_ui::active >= 0 &&
      profile_ui::active < static_cast<int>(profiles::SLOT_IDS.size())) {
    const auto index = static_cast<size_t>(profile_ui::active);
    profile["selected"] = profiles::SLOT_IDS[index];
    profile["template_version"] = profile_ui::state.slots[index].template_version;
    for (const auto& [key, value] : profile_ui::state.last_applied.items()) {
      if (profile_ui::Managed(key)) profile["last_applied"][key] = value;
    }
  }

  const auto plan = RequestedStagePlan();
  auto& stages = document["nr_stage_plan"];
  stages = {{"valid", plan.valid}, {"basis", "configured_stage_plan_not_observed_execution"},
            {"reason", stage_plan::ReasonText(plan.reason)}, {"passes", Json::array()}};
  for (uint32_t i = 0; i < plan.pass_count && i < plan.requested.size(); ++i) {
    stages["passes"].push_back({{"pass", i + 1}, {"requested_stage", stage_plan::Name(plan.requested[i])},
                                 {"planned_stage", stage_plan::Name(plan.effective[i])}});
  }
  return document;
}

inline nlohmann::json CaptureReportFeatureReceipts(reshade::api::effect_runtime* runtime) {
  using Json = nlohmann::json;
  Json receipts = {{"captured_filetime_utc", report::capture::Now()}};

  // Reuse the same current-output observations as Diagnostics. No new GPU
  // query, capture or sampling subscription is installed by a report.
  const auto output = SceneOutput(runtime);
  const auto now = SteadyNowNs();
  const auto scene = output ? scene_feed::Read(output) : scene_feed::Snapshot{};
  for (size_t i = 0; i < 3; ++i) {
    constexpr const char* names[] = {"NR", "SR", "FG"};
    const auto* used = SceneReaderReceipt(scene, static_cast<scene_feed::Consumer>(i), now);
    auto& entry = receipts["scene_data"][names[i]];
    entry = {{"status", used ? "selected_output_current_receipt" : "unavailable_no_current_receipt"}};
    if (used) {
      entry["sequence"] = used->sequence;
      entry["motion"] = SceneSourceLabel(used->motion);
      entry["depth"] = SceneSourceLabel(used->depth);
    }
  }

  NativeOutput12 native{};
  const auto sr_output = ReadSrOutput(runtime, &native);
  auto& sr_json = receipts["sr"];
  sr_json = {{"status", sr_output.path ? "observed_path" : "unavailable"},
             {"basis", sr_output.last_call ? "last_call_not_current_output" : "selected_output_path"},
             {"path", sr_output.path ? Json(sr_output.path) : Json(nullptr)},
             {"detail", sr_output.detail ? Json(sr_output.detail) : Json(nullptr)},
             {"state", static_cast<uint32_t>(sr_output.feature_state)},
             {"in_game_write", sr_output.in_game_write},
             {"ray_reconstruction", sr_output.rr},
             {"model_preset_reported", nullptr}};
  if (sr_output.size.Valid()) {
    sr_json["render_width"] = sr_output.size.render_width;
    sr_json["render_height"] = sr_output.size.render_height;
    sr_json["output_width"] = sr_output.size.output_width;
    sr_json["output_height"] = sr_output.size.output_height;
  }
  const auto binding = native.status.active && native.status.token &&
      native.observation.sr_token == native.status.token ? native.status : sr::Snapshot();
  if (sr_output.sr_token && sr_output.sr_token == binding.token && binding.active) {
    sr_json["sdk_create_preset"] = binding.create_preset >= 0 ? Json(binding.create_preset) : Json(nullptr);
    sr_json["model_preset_reported"] = binding.ngx_preset >= 0 ? Json(binding.ngx_preset) : Json(nullptr);
    sr_json["sdk_preset_override"] = binding.ngx_preset_override;
    sr_json["sdk_successes"] = binding.successes;
    sr_json["sdk_result"] = binding.last_result;
  }

  const auto window = ReadFrameGenerationMenuWindow(runtime, MatchRuntimeOutput(runtime), now);
  const auto& fg = window.actual;
  auto& fg_json = receipts["fg"];
  fg_json = {{"status", fg.current_output ? "selected_output_observation" : "unavailable"},
             {"owner", static_cast<uint32_t>(fg.owner)}, {"api", static_cast<uint32_t>(fg.route_api)},
             {"availability", static_cast<uint32_t>(fg.availability)},
             {"engine_installed", fg.installed_engine ? Json(static_cast<uint32_t>(*fg.installed_engine)) : Json(nullptr)},
             {"input_consumed", fg.consumed_input ? Json(static_cast<uint32_t>(*fg.consumed_input)) : Json(nullptr)},
             {"enabled", fg.enabled ? Json(*fg.enabled) : Json(nullptr)},
             {"first_color_read_submitted", fg.first_color_read_submitted},
             {"generation_scheduled", fg.generation_scheduled},
             {"generated_submitted", fg.generated_submitted}, {"generated_displayed", fg.generated_displayed}};
  if (fg.dlss) {
    fg_json["observed_dlss_model"] = fg.dlss->model;
    fg_json["observed_dlss_multiplier"] = fg.dlss->multiplier;
  }
  if (fg.dlss_rate) fg_json["reported_delivered_multiplier"] = fg.dlss_rate->delivered;
  if (fg.vfg_loaded_model) fg_json["vfg_loaded_model"] = *fg.vfg_loaded_model;
  if (fg.vfg_loaded_inference_backend) fg_json["vfg_loaded_inference_backend"] = *fg.vfg_loaded_inference_backend;
  if (fg.vfg_applied_multiplier) fg_json["vfg_applied_multiplier"] = *fg.vfg_applied_multiplier;

  // The existing HDR status publication has process scope, not a reliable
  // selected-output key; retain this distinction instead of inventing one.
  const auto hdr_status = hdr::Snapshot();
  receipts["hdr"] = {{"basis", "latest_process_hdr_publication_not_selected_output"},
                     {"state", static_cast<uint32_t>(hdr_status.state)}, {"backend", hdr_status.backend},
                     {"output", hdr_status.output}, {"requested_output", hdr_status.requested_output},
                     {"peak_nits", hdr_status.peak_nits}, {"accepted", hdr_status.accepted},
                     {"input_encoding", hdr_status.input_encoding}, {"input_format", hdr_status.input_format},
                     {"output_format", hdr_status.output_format}, {"internal_encoding", hdr_status.internal_encoding},
                     {"ordinal_receipt", hdr_status.ordinal_receipt}, {"reason", hdr_status.reason ? hdr_status.reason : "unknown"}};
  return receipts;
}
