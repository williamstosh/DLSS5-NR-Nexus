/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Include inside configuration-test main after LoadConfiguration and host fixture
// initialization. No namespace-scope includes are needed. This declares a local
// lambda, reusing runtime, Check, failed_key, ini_path and Bytes. Call explicitly
// with RunProfileRuntimeCases(std::filesystem::current_path() / "profile-runtime").
const auto RunProfileRuntimeCases = [&](const std::filesystem::path& outputdir) {
  namespace profile = runtime::profile_ui;
  namespace data = renodx::addons::dlss5::profiles;
  namespace profile_sr = renodx::addons::dlss5::sr;
  namespace fs = std::filesystem;
  using Json = data::Json;

  const auto root = fs::absolute(outputdir);
  fs::create_directories(root);
  const DWORD required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
  std::wstring previous_appdata(required, L'\0');
  if (required != 0) {
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", previous_appdata.data(), required);
    if (length >= required) throw std::runtime_error("LOCALAPPDATA changed during test setup.");
    previous_appdata.resize(length);
  }
  struct EnvironmentGuard {
    std::wstring previous;
    ~EnvironmentGuard() {
      SetEnvironmentVariableW(L"LOCALAPPDATA", previous.empty() ? nullptr : previous.c_str());
    }
  } environment_guard{previous_appdata};
  if (!SetEnvironmentVariableW(L"LOCALAPPDATA", (root / L"appdata").c_str())) {
    throw std::runtime_error("Cannot isolate profile appdata.");
  }
  if (profile::Busy()) throw std::runtime_error("Profile worker must be idle before these cases.");
  const auto original_configuration = profile::Snapshot();
  const auto original_failed_key = failed_key;
  const auto original_capability_validator = profile::capability_validator;
  const auto original_interaction_busy = profile::interaction_busy;
  // Synthetic DX12/model evidence makes the disk/transaction fixture eligible
  // under the shared capability gate; it is not a GPU execution proof.
  struct CapabilityEnvironmentGuard {
    bool dx12_seen = runtime::d3d12_swapchain_seen.load();
    bool dual_models = runtime::direct_runtime_requirements.dual_models;
    decltype(runtime::last_source_plan) source_plan = runtime::last_source_plan;
    bool source_rr = runtime::stage_source_rr.load();
    ~CapabilityEnvironmentGuard() {
      runtime::d3d12_swapchain_seen = dx12_seen;
      runtime::direct_runtime_requirements.dual_models = dual_models;
      runtime::last_source_plan = source_plan;
      runtime::stage_source_rr = source_rr;
      runtime::created_feature_ids.erase(reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9102}));
      runtime::create_contracts.erase(reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9102}));
    }
  } capability_environment_guard;
  runtime::d3d12_swapchain_seen = true;
  runtime::direct_runtime_requirements.dual_models = true;
  // Slot transactions need an observed game source after the source-evidence
  // fix; an identified DX12 backend alone cannot authorize Render templates.
  {
    renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
    const auto* source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9102});
    runtime::created_feature_ids[source] = runtime::kFeatureDlss;
    runtime::create_contracts[source].source_generation = 1;
    runtime::create_contracts[source].source_type_confirmed = true;
    runtime::create_contracts[source].source_feature = runtime::created_feature_ids[source];
    runtime::create_contracts[source].game_sr_evaluated = true;
    runtime::EvaluationStagePlan(source);
  }
  unsigned sequence = 0;
  std::string error;

  // Make pending debounce urgent once, then return as soon as the real worker
  // completes. A failure stops this suite instead of resetting an active worker.
  const auto settle = [&](bool urgent = true) {
    if (urgent && profile::dirty && !profile::save_failed) profile::Schedule(true);
    const auto deadline = GetTickCount64() + 10000;
    for (;;) {
      profile::Tick();
      if (!profile::Busy() && !profile::Resetting() && profile::pending_action == profile::Action::NONE
          && (!profile::dirty || profile::save_failed)) return;
      if (GetTickCount64() >= deadline) throw std::runtime_error("Profile worker did not settle within 10 seconds.");
      Sleep(1);
    }
  };
  const auto disk = [&]() {
    data::State result;
    const bool read = data::Read(profile::storage_path, profile::Validate, &result, &error);
    Check(read, "Profile worker publishes a readable manifest.");
    if (!read) throw std::runtime_error(error);
    return result;
  };
  const auto encoded = [](const data::State& state) { return data::internal::Encode(state); };
  const auto seed = [&]() {
    settle();
    failed_key.clear();
    profile::loaded = true;
    profile::writable = true;
    profile::dirty = profile::save_failed = false;
    profile::active = -1;
    profile::undo = {};
    profile::first_install = {};
    profile::capability_validator = {};
    profile::interaction_busy = {};
    profile::fresh_storage = false;
    profile::pending_action = profile::Action::NONE;
    profile::pending_index = -1;
    profile::serial = 0;
    profile::notice.clear();
    profile::defaults_snapshot = profile::Snapshot(true);
    profile::observed_snapshot = profile::Snapshot();
    profile::observed_epoch = runtime::profile_commit_epoch.load();
    profile::observed_reload_epoch = runtime::profile_reload_epoch.load();
    profile::state = data::EmptyState(std::string(64, 'a'));
    profile::game_id = std::string(24, '0') + std::to_string(10000000u + ++sequence);
    if (!data::StoragePath(profile::game_id, &profile::storage_path, &error)) throw std::runtime_error(error);
    if (fs::exists(profile::storage_path)) throw std::runtime_error("Profile test directory must be fresh.");
  };
  const auto commit = [&](const runtime::Setting& setting, float value) {
    // Commit owns RuntimeLock for model/recreate paths; never acquire the
    // nonrecursive runtime mutex around this public operation.
    setting.Commit(value);
    // Production Commit increments the epoch; Observe must consume it.
    profile::Observe();
    profile::Tick();
  };
  const auto select = [&](int index) {
    std::optional<bool> completed;
    Check(profile::Request(profile::Action::SWITCH, index, nullptr,
                           [&](bool success) { completed = success; }),
          "Profile switch request is accepted by the ordinary transaction.");
    settle();
    Check(completed == true, "Profile switch reports actual transaction completion.");
    Check(profile::active == index, ("Requested populated Slot becomes active: " + profile::notice).c_str());
  };

  {
    namespace adapter = runtime::preset_ui;
    namespace presets = renodx::addons::dlss5::presets;
    const auto before = adapter::Capture(presets::Scope::FULL, Json::object());
    runtime::kSetEditReuse.Commit(1.f);
    const auto shared = adapter::Capture(presets::Scope::QUALITY, {{"name", "Synthetic x2 request"}});
    presets::Document imported;
    Check(presets::Parse(presets::Serialize(shared), &imported)
              && imported.settings["NREditReuse"] == true,
          "Quality capture and share-text round trip retain the x2 boolean request.");
    runtime::kSetEditReuse.Commit(0.f);
    const auto previous = profile::Snapshot();
    auto requested = previous;
    requested["NREditReuse"] = true;
    const auto reset_epoch = runtime::history_reset_epoch.load();
    const auto restore_epoch = runtime::present_restore_configuration.epoch;
    const auto saved_request_is = [](bool expected) {
      bool value = !expected;
      return reshade::get_config_value(nullptr, runtime::kConfigSection, "NREditReuse", value) && value == expected;
    };
    const presets::Document request{.scope = presets::Scope::QUALITY,
                                    .settings = {{"NREditReuse", imported.settings.at("NREditReuse")}}};
    Check(adapter::Apply(request, false, true, &error) && profile::Snapshot() == requested && saved_request_is(true)
              && runtime::history_reset_epoch.load() == reset_epoch
              && runtime::present_restore_configuration.epoch == restore_epoch,
          "Applying a shared x2 request changes only that setting and preserves both history epochs.");
    Check(adapter::Undo(&error) && profile::Snapshot() == previous && saved_request_is(false)
              && runtime::history_reset_epoch.load() == reset_epoch
              && runtime::present_restore_configuration.epoch == restore_epoch,
          "Undo restores the prior x2 request and preserves both history epochs.");
    auto mixed = request;
    mixed.settings["NRIntensity"] = (runtime::intensity.load() == 0.5f ? 0.75f : 0.5f);
    Check(adapter::Apply(mixed, false, true, &error) && saved_request_is(true)
              && runtime::intensity.load() == mixed.settings.at("NRIntensity").get<float>()
              && runtime::history_reset_epoch.load() == reset_epoch + 1
              && runtime::present_restore_configuration.epoch == restore_epoch + 1,
          "An x2 change in a batch preserves the other setting's configuration effect.");
    Check(adapter::Undo(&error) && profile::Snapshot() == previous && saved_request_is(false)
              && runtime::history_reset_epoch.load() == reset_epoch + 2
              && runtime::present_restore_configuration.epoch == restore_epoch + 2,
          "Undo of a mixed batch publishes the other setting's configuration effect once.");
    Check(adapter::Apply(request, false, false, &error), "Enable the x2 request for the legacy preset check.");
    Check(adapter::Apply({.scope = presets::Scope::QUALITY, .settings = {{"NRIntensity", 0.75f}}}, false, false, &error)
              && runtime::edit_reuse_enabled.load(),
          "An older partial preset without x2 preserves the current request.");
    const auto* rule = presets::FindRule("NREditReuse");
    for (const Json invalid : {Json(0), Json(1), Json("true"), Json(nullptr)}) {
      Check(rule != nullptr && !adapter::ValidateValue(*rule, invalid),
            "The x2 preset field rejects non-boolean values.");
    }
    Check(adapter::DefaultsDocument(0).settings["NREditReuse"] == false,
          "Quality page defaults restore the disabled x2 request.");
    Check(adapter::Apply(before, true, false, &error), "Restore fixture after x2 preset checks.");
  }

  // Exercise the registry adapters directly; no GPU execution is claimed here.
  {
    namespace adapter = runtime::preset_ui;
    namespace presets = renodx::addons::dlss5::presets;
    const auto before = adapter::Capture(presets::Scope::FULL, Json::object());
    Json settings{{"NRPasses", 2u}};
    for (unsigned pass = 2; pass <= 4; ++pass) {
      const auto prefix = "NRPass" + std::to_string(pass);
      const auto mode_key = prefix + "ResolutionMode";
      const auto scale_key = prefix + "ResolutionScale";
      const auto* mode = adapter::FindSetting(mode_key);
      const auto* scale = adapter::FindSetting(scale_key);
      Check(mode != nullptr && mode->u != nullptr && mode->fallback == 0.f,
            "Pass resolution mode is registered as uint32 with inherited default.");
      Check(scale != nullptr && scale->f != nullptr && scale->fallback == 1.f,
            "Pass resolution scale is registered as float with full-size default.");
      settings[mode_key] = 2u;
      settings[scale_key] = 0.67f;
    }
    Check(adapter::Apply({.scope = presets::Scope::FULL, .settings = settings}, false, true, &error),
          "Full preset applies independent resolution settings, including inactive passes.");
    const auto full = adapter::Capture(presets::Scope::FULL, Json::object());
    const auto quality = adapter::Capture(presets::Scope::QUALITY, Json::object());
    const auto multipass = adapter::Capture(presets::Scope::QUALITY_MULTIPASS, Json::object());
    presets::Document imported;
    Check(presets::Parse(presets::Serialize(full), &imported) && imported.settings == full.settings,
          "Independent resolution survives preset export/import without schema change.");
    for (unsigned pass = 2; pass <= 4; ++pass) {
      const auto prefix = "NRPass" + std::to_string(pass);
      for (const auto* suffix : {"ResolutionMode", "ResolutionScale"}) {
        const auto key = prefix + suffix;
        Check(full.settings.contains(key) && full.settings[key] == settings[key],
              "Full backup captures enabled and inactive pass resolution.");
        Check(!quality.settings.contains(key) && multipass.settings.contains(key) == (pass == 2),
              "Quality excludes overrides; Quality plus Multi-Pass captures only enabled pass resolution.");
        Check(profile::Managed(key) && profile::Snapshot()[key] == settings[key],
              "Slot registry manages resolution settings even for inactive passes.");
      }
    }
    for (const auto* key : {"NRFollowInputRes", "NRResolutionScale", "NRLookUpsample", "NRPass2Stage",
                            "NRPass2Preset", "NRPass2FollowPass1", "NRPass2LookFollowPass1"}) {
      Check(full.settings[key] == before.settings[key],
            "Resolution overrides preserve global resolution, upsampling, Stage, model and inheritance.");
    }
    Check(adapter::Undo(&error) && adapter::Capture(presets::Scope::FULL, {}).settings == before.settings,
          "Undo restores the exact pre-resolution preset snapshot.");
    Check(adapter::Apply(imported, true, false, &error), "Import restores exported resolution values.");
    Check(adapter::Apply({.scope = presets::Scope::QUALITY, .settings = {{"NRIntensity", 0.75f}}}, false, false, &error),
          "Old partial preset remains applicable.");
    for (const auto& [key, value] : settings.items()) {
      Check(adapter::ReadSetting(key) == value, "Missing resolution fields preserve current settings.");
    }
    for (unsigned pass = 2; pass <= 4; ++pass) {
      const auto prefix = "NRPass" + std::to_string(pass);
      const auto* mode_rule = presets::FindRule(prefix + "ResolutionMode");
      const auto* scale_rule = presets::FindRule(prefix + "ResolutionScale");
      for (const Json invalid : {Json(-1), Json(3), Json(1.5), Json(true), Json("2")}) {
        Check(mode_rule != nullptr && !adapter::ValidateValue(*mode_rule, invalid),
              "Resolution mode rejects invalid range and non-integer types.");
      }
      for (const Json invalid : {Json(0.32f), Json(1.01f), Json(true), Json("0.67")}) {
        Check(scale_rule != nullptr && !adapter::ValidateValue(*scale_rule, invalid),
              "Resolution scale rejects invalid range and nonnumeric types.");
      }
      for (unsigned mode = 0; mode <= 2; ++mode) {
        Check(mode_rule != nullptr && adapter::ValidateValue(*mode_rule, mode), "All resolution modes are accepted.");
      }
      Check(scale_rule != nullptr && adapter::ValidateValue(*scale_rule, 0.33f)
                && adapter::ValidateValue(*scale_rule, 1.f), "Resolution scale endpoints are accepted.");
    }
    Check(adapter::Apply(before, true, false, &error), "Restore fixture after resolution adapter checks.");
  }

  seed();
  const auto initial = profile::Snapshot();
  const auto initial_ini = Bytes();
  const auto initial_writes = writes.size();
  profile::Observe();
  profile::Tick();
  Check(profile::Snapshot() == initial && Bytes() == initial_ini && writes.size() == initial_writes,
        "First empty profile state leaves configuration untouched.");
  Check(!fs::exists(profile::storage_path) && profile::active == -1 && !profile::dirty,
        "First empty state does not manufacture a selected profile or disk write.");
  // Run the production startup worker, including executable SHA256, generated
  // identity and real local file reads. No fixture worker result is substituted.
  profile::loaded = false;
  profile::Initialize();
  settle(false);
  Check(profile::loaded && profile::state.owner.size() == 64 && profile::game_id.size() == 32,
        "Initialize worker derives executable owner and random game identity.");
  Check(profile::Snapshot() == initial && Bytes() == initial_ini && writes.size() == initial_writes,
        "Real first startup does not write configuration or apply a profile.");
  const auto actual_owner = profile::state.owner;
  const auto actual_id = profile::game_id;
  const auto actual_path = profile::storage_path;
  profile::Assign(3, initial, true);
  settle();
  const auto saved_startup = disk();
  profile::loaded = false;
  profile::Initialize();
  settle(false);
  Check(profile::state.owner == actual_owner && profile::game_id == actual_id && profile::storage_path == actual_path
            && profile::state.revision == saved_startup.revision && profile::active == 3,
        "Real restart reads ProfileGameId and restores matching disk association.");
  seed();
  const auto empty_state = encoded(profile::state);
  profile::Request(profile::Action::SWITCH, 3);
  settle();
  Check(encoded(profile::state) == empty_state && profile::Snapshot() == initial,
        "Selecting empty custom Slot never clears running settings.");
  const auto original_guides = runtime::ReadPresentRestoreRaw("NRPresentGuides");
  Check(!original_guides, "The profile fixture starts without retired NR guide metadata.");
  Check(runtime::preset_ui::Apply({.scope = renodx::addons::dlss5::presets::Scope::FULL,
                                   .settings = {{"NRPresentGuides", 2u}}}, true, true, &error),
        "Import an explicit legacy value into the game configuration.");
  for (const int index : {1, 2}) {
    select(index);
    Check(!profile::Snapshot().contains("NRPresentGuides") && runtime::preset_ui::ReadSetting("NRPresentGuides") == 2u,
          "A new Present recipe keeps the game's archived guide value.");
  }
  const Json old_guides{{"NRPresentGuides", 0u}, {"NRNativeDlaa", 1u}, {"NRMotionEstimator", 1u},
                        {"NRAmdFlowRefinement", 0u}, {"NRAdaptiveTargetFPS", 135.f}};
  const auto prior_fps = runtime::kSetAdaptiveTargetFps.Get();
  commit(runtime::kSetUnifiedDlssSr, 0.f);
  commit(runtime::kSetMotionEstimator, 0.f);
  profile::Assign(3, old_guides);
  settle();
  select(3);
  Check(runtime::ReadPresentRestoreRaw("NRPresentGuides") == "2" && disk().slots[3].snapshot.at("NRPresentGuides") == 0u,
        "The saved Slot retains zero without replacing the game's archived value.");
  Check(runtime::kSetMotionEstimator.Get() == 1.f && runtime::kSetUnifiedDlssSr.Get() == 0.f
            && runtime::kSetAdaptiveTargetFps.Get() == prior_fps && profile::Snapshot().at("NRMotionEstimator") == 1u
            && disk().slots[3].snapshot == old_guides,
        "A legacy Slot restores its explicit estimator without enabling archived DLAA, changing FPS or adding fields.");
  profile::Request(profile::Action::UNDO);
  settle();
  Check(runtime::preset_ui::ReadSetting("NRPresentGuides") == 2u && runtime::kSetMotionEstimator.Get() == 0.f
            && runtime::kSetUnifiedDlssSr.Get() == 0.f && runtime::kSetAdaptiveTargetFps.Get() == prior_fps,
        "Undo restores the previous motion choice without rewriting independent settings or metadata.");
  Check(runtime::preset_ui::Undo(&error) && !runtime::ReadPresentRestoreRaw("NRPresentGuides"),
        "Undoing the compatibility import restores the missing key.");
  select(3);
  Check(!runtime::ReadPresentRestoreRaw("NRPresentGuides"), "An old Slot cannot create the retired key in the game INI.");
  profile::Request(profile::Action::UNDO);
  settle();
  Check(!runtime::ReadPresentRestoreRaw("NRPresentGuides")
            && runtime::preset_ui::ReadSetting("NRPresentGuides") == runtime::defaults::kPresentGuides,
        "Undoing a legacy Slot restores the missing guide key and its runtime fallback.");
  select(3);
  commit(runtime::kSetIntensity, 0.475f);
  commit(runtime::kSetMotionEstimator, 0.f);
  commit(runtime::kSetAmdFlowRefinement, 1.f);
  settle();
  profile::Assign(3, profile::Snapshot(), true);
  settle();
  const auto saved_picture = disk().slots[3].snapshot;
  Check(saved_picture.at("NRPresentGuides") == 0u && !runtime::ReadPresentRestoreRaw("NRPresentGuides")
            && saved_picture.at("NRNativeDlaa") == 1u && saved_picture.at("NRAdaptiveTargetFPS") == 135.f
            && saved_picture.at("NRMotionEstimator") == 0u && saved_picture.at("NRAmdFlowRefinement") == 1u,
        "Saving a Slot keeps all three archived values but captures the edited estimator and refinement.");
  seed();

  if (test_case == "profiles") {
    namespace adapter = runtime::preset_ui;
    namespace cfg = renodx::addons::dlss5::fg_route_config;
    namespace files = renodx::addons::dlss5::presets;
    namespace pipeline = renodx::addons::dlss5::pipeline_preset;
    const auto pump = [] {
      const auto deadline = GetTickCount64() + 6000;
      do {
        runtime::PumpFgConfiguration();
        std::this_thread::yield();
      } while (runtime::FgConfigurationPending() && GetTickCount64() < deadline);
      if (runtime::FgConfigurationPending()) throw std::runtime_error("Pending FG preset transaction timed out.");
    };
    const files::Document automatic{.scope = files::Scope::LOCAL_PIPELINE, .settings = pipeline::AutomaticSources()};
    const auto original = runtime::ReadFgRouteRaw();
    const auto route = runtime::ReadFgRouteIntent().route;
    const auto guides = Read("NRPresentGuides");
    const auto saved_feed = runtime::ReadPresentRestoreRaw("NRSceneFeed");
    const auto original_feed = runtime::kSetSceneFeed.Get();
    commit(runtime::kSetSceneFeed, 0.f);
    const runtime::FgRenderScope render;
    for (const auto algorithm : {pipeline::routes::Algorithm::VFG, pipeline::routes::Algorithm::XESS}) {
      const auto selected = static_cast<uint32_t>(algorithm);
      Check(runtime::RememberPendingFgAlgorithm(selected), "Save the player's unfinished algorithm selection.");
      pump();
      const auto pending = runtime::ReadFgRouteRaw();
      constexpr const char* field = "NRIndependentVFGMultiplier";
      const bool edit_rate = algorithm == pipeline::routes::Algorithm::VFG;
      if (edit_rate) {
        Check(WritePrivateProfileStringA(runtime::kConfigSection, field, "4", ini_path.c_str()) != FALSE,
              "Stage an external rate edit.");
      }
      Check(adapter::Apply(automatic, true, true, &error), "Restore Scene Feed with a pending algorithm.");
      pump();
      Check(runtime::kSetSceneFeed.Get() == 1.f && Read("NRPresentGuides") == guides
                && runtime::ReadFgRouteRaw() == pending && cfg::Decode(pending, data::ExecutableOwner()).pending_algorithm == selected
                && runtime::ReadFgRouteIntent().route == route && Read(cfg::PENDING_EDIT) == pending.at(cfg::PENDING_EDIT),
            "Restoring Scene Feed keeps the exact pending stamp and the selected FG route.");
      Check(adapter::Undo(&error), "Undo the Scene Feed change.");
      pump();
      Check(runtime::ReadFgRouteRaw() == pending && runtime::kSetSceneFeed.Get() == 0.f
                && Read(cfg::PENDING_EDIT) == pending.at(cfg::PENDING_EDIT) && Read("NRPresentGuides") == guides,
            "Undo restores the disabled Scene Feed without rewriting the FG stamp or retired metadata.");
      if (edit_rate) {
        Check(Read(field) == "4", "An unrelated external rate edit survives both operations.");
        const auto saved = cfg::Value(pending, field);
        Check(WritePrivateProfileStringA(runtime::kConfigSection, field, saved ? saved->c_str() : nullptr, ini_path.c_str()) != FALSE,
              "Restore the isolated rate fixture.");
      }
    }
    runtime::kSetSceneFeed.Store(original_feed);
    Check(WritePrivateProfileStringA(runtime::kConfigSection, "NRSceneFeed", saved_feed ? saved_feed->c_str() : nullptr,
                                     ini_path.c_str()) != FALSE, "Restore Scene Feed including its original key presence.");
    Check(runtime::WriteFgRouteGroup({{cfg::PENDING_EDIT, cfg::Value(original, cfg::PENDING_EDIT)}})
              && runtime::ReadFgRouteRaw() == original, "Restore the initial FG selection.");
  }

  {
    namespace adapter = runtime::preset_ui;
    namespace files = renodx::addons::dlss5::presets;
    using enum files::Scope;
    namespace ui = renodx::addons::dlss5::ui;
    const auto display = [](const char* key, unsigned value) {
      return adapter::PreviewValue(files::FindRule(key), value);
    };
    Check(display("NRHookPoint", 0) == ui::Tr("After SR") && display("NRHookPoint", 1) == ui::Tr("Before SR")
              && display("NRHookPoint", 2) == ui::Tr("Present")
              && display("NRPass2Stage", 0) == ui::Tr("Same as previous")
              && display("NRPass2Stage", 1) == ui::Tr("Before SR")
              && display("NRPass3Stage", 2) == ui::Tr("After SR") && display("NRPass4Stage", 3) == ui::Tr("Present"),
          "Preset previews distinguish the root and per-layer execution position encodings.");
    Check(display("NRPresentGuides", 0) == "0" && display("NRPresentGuides", 1) == "1"
              && display("NRPresentGuides", 2) == "2", "Legacy values have no selectable source labels.");
    const auto previous_preview = adapter::preview;
    const auto previous_export = adapter::export_document;
    const bool previous_compatibility = adapter::compatibility;
    const auto baseline = profile::Snapshot();
    const auto fg = runtime::ReadFgRouteRaw();
    const auto sr = runtime::kSetUnifiedDlssSr.Get();
    const auto target_fps = runtime::kSetAdaptiveTargetFps.Get();
    const auto feed = runtime::kSetSceneFeed.Get();
    const auto target_mode = runtime::kSetDlssSrMode.Get();
    const auto supplied = [](const files::Document& document, bool include_game = true) {
      Json values = Json::object();
      for (const auto& row : adapter::Preview(document, include_game)) {
        if (row.supplied && (row.apply || std::string_view(row.status) == "Unchanged")) values[row.key] = row.after;
      }
      return values;
    };
    const auto* input_rule = files::FindRule("NRFrameGenerationInput");
    Check(input_rule && adapter::ValidateValue(*input_rule, 0u) && adapter::ValidateValue(*input_rule, 4u)
              && adapter::ValidateValue(*input_rule, 5u) && !adapter::ValidateValue(*input_rule, 6u),
          "FG accepts the original explicit inputs and the separate Auto request.");
    const files::Document old_dlaa{.scope = FULL, .settings = {{"NRNativeDlaa", 1u}, {"NRTemporalGuideEstimation", true}}};
    const Json migrated = {{"NRUnifiedDLSSSR", true}, {"NRDLSSSRMode", 6u}};
    auto standalone = old_dlaa;
    standalone.settings["NRUnifiedDLSSSR"] = false;
    Check(supplied(standalone) == migrated && supplied(old_dlaa, false).empty()
              && supplied({.scope = QUALITY, .settings = old_dlaa.settings}).empty(),
          "Only an opted-in legacy Full backup can move active standalone DLAA to the native SR target.");
    auto inactive = old_dlaa;
    inactive.settings["NRTemporalGuideEstimation"] = false;
    Check(supplied(inactive).empty(), "A disabled legacy estimator cannot turn on SR.");
    inactive.settings.erase("NRTemporalGuideEstimation");
    Check(supplied(inactive) == (runtime::LegacyEstimationWasEnabled() && !sr ? migrated : Json::object()),
          "A missing flag uses only the old local estimation setting.");
    auto modern = old_dlaa;
    modern.settings["NRDLSSSRMode"] = 0u;
    Check(supplied(modern) == Json{{"NRDLSSSRMode", 0u}},
          "An explicit follow-game target wins over stale DLAA metadata without turning on SR.");
    modern.settings.erase("NRDLSSSRMode");
    modern.settings["NRSceneFeed"] = false;
    Check(supplied(modern) == Json{{"NRSceneFeed", false}}, "Scene Feed identifies a modern sparse backup.");
    const auto raw_sr = runtime::ReadPresentRestoreRaw("NRUnifiedDLSSSR");
    const auto raw_mode = runtime::ReadPresentRestoreRaw("NRDLSSSRMode");
    auto reduced = standalone;
    reduced.settings.update({{"NRDLSSSRUnifiedRatio", true}, {"NRDLSSSRGlobalRatio", 5000u}, {"NRDLSSSRRatioNativeAA", 7500u}});
    auto expected_sr = reduced.settings;
    expected_sr.erase("NRNativeDlaa");
    expected_sr.erase("NRTemporalGuideEstimation");
    expected_sr.update({{"NRUnifiedDLSSSR", true}, {"NRDLSSSRMode", 0u}, {"NRDLSSSRUnifiedRatio", false}});
    Check(supplied(reduced) == expected_sr && supplied(reduced, false).empty(),
          "Full preview keeps both reduced scales but selects per-mode game quality for Present DLAA.");
    const auto raw_unified = runtime::ReadPresentRestoreRaw("NRDLSSSRUnifiedRatio");
    const auto raw_global = runtime::ReadPresentRestoreRaw("NRDLSSSRGlobalRatio");
    const auto raw_native = runtime::ReadPresentRestoreRaw("NRDLSSSRRatioNativeAA");
    Check(adapter::Apply(reduced, true, true, &error) && runtime::EffectiveNativeDlaaEnabled()
              && runtime::kSetDlssSrUnifiedRatio.Get() == 0.f && runtime::kSetDlssSrMode.Get() == 0.f
              && runtime::ReadPresentRestoreRaw("NRDLSSSRGlobalRatio") == "5000"
              && runtime::ReadPresentRestoreRaw("NRDLSSSRRatioNativeAA") == "7500"
              && adapter::Undo(&error) && runtime::ReadPresentRestoreRaw("NRDLSSSRUnifiedRatio") == raw_unified
              && runtime::ReadPresentRestoreRaw("NRDLSSSRGlobalRatio") == raw_global
              && runtime::ReadPresentRestoreRaw("NRDLSSSRRatioNativeAA") == raw_native,
          "Applying and undoing a reduced legacy Full restores the original scope and scale keys exactly.");
    reduced.settings["NRUnifiedDLSSSR"] = true;
    expected_sr["NRDLSSSRUnifiedRatio"] = true;
    Check(supplied(reduced) == expected_sr, "An explicitly active SR request keeps the original global scope.");
    Check(adapter::Apply(standalone, true, true, &error) && runtime::kSetUnifiedDlssSr.Get() == 1.f
              && runtime::kSetDlssSrMode.Get() == 6.f && runtime::ReadFgRouteRaw() == fg
              && supplied(old_dlaa).empty()
              && adapter::Undo(&error) && runtime::kSetUnifiedDlssSr.Get() == sr && runtime::kSetDlssSrMode.Get() == target_mode
              && runtime::ReadPresentRestoreRaw("NRUnifiedDLSSSR") == raw_sr
              && runtime::ReadPresentRestoreRaw("NRDLSSSRMode") == raw_mode,
          "Applying and undoing a DLAA migration preserves key presence and never changes FG.");
    adapter::compatibility = false;
    const auto initial_serial = profile::serial;
    adapter::preview = {.scope = FULL, .settings = {{"NRPresentGuides", 2u}, {"NRNativeDlaa", 1u},
                                                   {"NRTemporalGuideEstimation", true}, {"NRMotionEstimator", 0u}}};
    Check(!adapter::AssignPreviewToSlot(3) && !profile::state.slots[3].populated && profile::serial == initial_serial,
          "A Full backup without any NR picture fields cannot create an empty Slot from the current game.");
    // Identical settings in a legacy Full backup and a saved Slot must take
    // different paths. The latter carries inert metadata, not a DLAA request.
    adapter::compatibility = true;
    adapter::preview = standalone;
    const auto restored = adapter::SlotPreview(3);
    Check(std::ranges::any_of(restored, [](const auto& row) {
            return row.key == "NRDLSSSRMode" && row.supplied && row.apply && row.after == 6u;
          }), "Opted-in Full to Slot uses the same active legacy DLAA migration as a live import.");
    const auto archived = files::SlotDocument(Json::object(), standalone.settings);
    Check(supplied(archived) == Json{{"NRUnifiedDLSSSR", false}},
          "A marked Slot never migrates archived standalone DLAA or its old estimator flag.");
    const Json pipeline_fields{{"NeuralUplift", false}, {"NRSceneFeed", false}, {"NRUnifiedDLSSSR", false},
                         {"NRDLSSSRMode", 0u}, {"NRDLSSSRPreset", 100u}, {"NRDLSSSRRatioNativeAA", 5000u},
                         {"NRFrameGenerationInput", 0u}, {"NRDLSSMFGMultiplier", 2u}, {"NRMotionEstimator", 0u},
                         {"NRIntensity", .625f}, {"NRPasses", 1u}, {"NRPass4Intensity", .375f}, {"NRNativeDlaa", 1u}};
    adapter::export_document = files::SlotDocument(Json::object(), pipeline_fields);
    const auto picture = adapter::ExportSnapshot(QUALITY, Json::object());
    const auto layers = adapter::ExportSnapshot(QUALITY_MULTIPASS, Json::object());
    Check(!files::IsSlotDocument(picture) && picture.settings == Json{{"NRIntensity", .625f}}
              && layers.settings == Json{{"NRIntensity", .625f}, {"NRPasses", 1u}},
          "Narrow exports contain only requested picture fields and enabled layers.");
    const auto pipeline_file = adapter::ExportSnapshot(FULL, {{"name", "Shared profile"}});
    const auto encoded_slot = files::Serialize(pipeline_file);
    auto unknown_version = Json::parse(encoded_slot);
    unknown_version["metadata"]["created_with"] = "nr-nexus-slot/6";
    Check(!files::Parse(unknown_version.dump(), &adapter::preview, &error),
          "An unsupported Slot version cannot be interpreted as a legacy Full backup.");
    Check(files::Parse(encoded_slot, &adapter::preview, &error)
              && files::IsSlotDocument(adapter::preview) && adapter::preview.settings == pipeline_fields,
          "Complete Slot exports retain inactive layers and sparse SR and FG requests.");
    adapter::compatibility = false;
    Check(adapter::AssignPreviewToSlot(3), "Import a v5 Slot without filling missing game defaults.");
    settle();
    Check(disk().slots[3].snapshot == pipeline_fields && profile::Snapshot() == baseline
              && runtime::ReadFgRouteRaw() == fg, "Assigning the file preserves missing keys and does not apply it.");
    seed();
    for (int index = 3; index < 6; ++index) {
      const auto value = static_cast<unsigned>(index - 3);
      Json stored{{"NRIntensity", .625f}, {"NRHookPoint", value}, {"NRPasses", 1u}, {"NRPass2Stage", 1u},
                  {"NRPass3Stage", 2u}, {"NRPass4Stage", 3u}, {"NRPass4Intensity", .375f}, {"NRPresentGuides", value},
                  {"NRNativeDlaa", 1u}, {"NRMotionEstimator", 0u}, {"NRNvofPreset", value},
                  {"NRAmdFlowRefinement", 1u}, {"NRAdaptiveTargetFPS", 95.f}};
      adapter::export_document = files::SlotDocument(Json::object(), stored);
      const auto shared = adapter::ExportSnapshot(FULL, {{"name", "Legacy Slot"}});
      Check(files::Parse(files::Serialize(shared), &adapter::preview, &error)
                && adapter::preview.settings == stored, "Slot file preserves inactive passes and explicit guides, including zero.");
      const auto rows = adapter::SlotPreview(index);
      Check(std::any_of(rows.begin(), rows.end(), [value](const auto& row) {
              return row.key == "NRPresentGuides" && row.before.is_null() && row.after == value && row.apply;
            }), "Direct Slot import previews the explicit override relative to the empty target Slot.");
      Check(adapter::AssignPreviewToSlot(index), "Import a saved profile into a custom Slot.");
      settle();
      Check(disk().slots[index].snapshot == stored, "Slot assignment persists the complete saved profile.");
      select(index);
      Check(disk().slots[index].snapshot == stored, "Selection must not expand a sparse saved Slot.");
      data::RemoveSlotMetadata(stored);
      const auto current = profile::Snapshot();
      for (const auto& [key, entry] : stored.items()) {
        Check(current.contains(key) && current.at(key) == entry, "The requested active and dormant Slot values are restored.");
      }
      Check(runtime::ReadPresentRestoreRaw("NRPresentGuides") == original_guides
                && profile::ResolveSlot(index, disk().slots[index]).at("NRPresentGuides") == value
                && runtime::ReadFgRouteRaw() == fg && runtime::kSetUnifiedDlssSr.Get() == sr
                && runtime::kSetAdaptiveTargetFps.Get() == target_fps && runtime::kSetSceneFeed.Get() == feed
                && runtime::kSetDlssSrMode.Get() == target_mode,
            "Selecting a saved Slot restores stages and keeps archived metadata separate from the game.");
      const auto captured = adapter::Capture(QUALITY_MULTIPASS, {}).settings;
      Check(!captured.contains("NRPresentGuides") && !captured.contains("NRNativeDlaa")
                && !captured.contains("NRSceneFeed") && !captured.contains("NRMotionEstimator")
                && !captured.contains("NRAmdFlowRefinement") && !captured.contains("NRNvofPreset"),
            "New quality captures never absorb shared settings or an active legacy override.");
    }
    const auto active_state = encoded(profile::state);
    const auto active_serial = profile::serial;
    adapter::compatibility = false;
    adapter::preview = {.scope = QUALITY, .settings = {{"NRPresentGuides", 0u}, {"NRMotionEstimator", 1u}}};
    Check(!adapter::AssignPreviewToSlot(5, false) && profile::active == 5 && encoded(profile::state) == active_state
              && profile::serial == active_serial && profile::undo.available && profile::undo.configuration,
          "An assignment with every field skipped preserves selection and the pending Slot Undo.");
    const auto original_slot = disk().slots[3].snapshot;
    adapter::preview = {.scope = FULL, .settings = {{"NRPresentGuides", 2u}, {"NRSceneFeed", false},
                                                   {"NRDLSSSRMode", 6u}, {"NRMotionEstimator", 1u},
                                                   {"NRAmdFlowRefinement", 0u}, {"NRIntensity", 0.5f},
                                                   {"NRAdaptiveTargetFPS", 120.f}, {"NRHdrBackend", 1u},
                                                   {"NeuralUplift", false}, {"NRFrameGenerationInput", 5u}}};
    Check(adapter::AssignPreviewToSlot(3), "Assign only NR picture fields from a Full backup without compatibility.");
    settle();
    auto expected = original_slot;
    expected["NRIntensity"] = 0.5f;
    Check(disk().slots[3].snapshot == expected, "The opt-out keeps the target Slot's existing scene values.");
    adapter::compatibility = true;
    Check(adapter::AssignPreviewToSlot(3, false), "Opted-in Full imports may supply managed pipeline requests.");
    settle();
    expected.update({{"NRSceneFeed", false}, {"NRDLSSSRMode", 6u}, {"NRMotionEstimator", 1u},
                     {"NRAmdFlowRefinement", 0u}, {"NeuralUplift", false}, {"NRFrameGenerationInput", 5u}});
    Check(disk().slots[3].snapshot == expected, "Full import excludes independent preferences and old Slot metadata.");
    adapter::preview = {.scope = QUALITY_MULTIPASS, .settings = {{"NRPasses", 1u}, {"NRPass4Stage", 1u}, {"NRPresentGuides", 1u}}};
    adapter::compatibility = false;
    Check(adapter::AssignPreviewToSlot(3, false), "Manager assignment honors the compatibility opt-out.");
    settle();
    Check(disk().slots[3].snapshot == expected, "Manager assignment skips inactive layers and compatibility fields.");
    adapter::compatibility = true;
    Check(adapter::AssignPreviewToSlot(3, false), "Manager assignment accepts an explicit compatibility opt-in.");
    settle();
    expected["NRPresentGuides"] = 1u;
    Check(disk().slots[3].snapshot == expected, "Only the explicit NR guide compatibility value reaches the Slot.");
    adapter::preview.settings = {{"NRPass3Stage", 0u}, {"NRMotionEstimator", 0u},
                                 {"NRUnifiedDLSSSR", true}, {"NRFrameGenerationInput", 3u}};
    Check(adapter::AssignPreviewToSlot(3), "A sparse direct profile can explicitly restore follow-previous.");
    settle();
    expected["NRPass3Stage"] = 0u;
    expected["NRMotionEstimator"] = 0u;
    Check(disk().slots[3].snapshot == expected,
          "An old Slot restores archived motion parameters without importing out-of-scope SR and FG fields.");
    adapter::preview.settings = {{"NRPresentGuides", 3u}};
    Check(!adapter::AssignPreviewToSlot(3) && profile::state.slots[3].snapshot == expected,
          "An invalid guide override cannot replace a saved Slot.");
    adapter::preview = previous_preview;
    adapter::export_document = previous_export;
    adapter::compatibility = previous_compatibility;
    Check(profile::ApplySnapshot(baseline, &error), "Restore NR settings after Slot file checks.");
    seed();
  }

  const Json legacy_custom{{"NRIntensity", .375f}, {"NRPass4Stage", 2u}};
  profile::Assign(3, legacy_custom);
  settle();
  Check(!disk().slots[3].snapshot.contains("NREditReuse"),
        "An older custom Slot can remain stored without an x2 field.");
  commit(runtime::kSetEditReuse, 1.f);
  commit(runtime::kSetUnifiedDlssSr, 0.f);
  commit(runtime::kSetSceneFeed, 0.f);
  const auto sparse_fg = runtime::ReadFgRouteRaw();
  select(3);
  Check(runtime::edit_reuse_enabled.load() && runtime::kSetUnifiedDlssSr.Get() == 0.f
            && runtime::kSetSceneFeed.Get() == 0.f && runtime::ReadFgRouteRaw() == sparse_fg
            && disk().slots[3].snapshot == legacy_custom,
        "Selecting a sparse custom Slot preserves missing x2, Scene Feed, SR and FG choices.");
  commit(runtime::kSetIntensity, .5f);
  settle();
  auto edited_custom = legacy_custom;
  edited_custom["NRIntensity"] = .5f;
  Check(disk().slots[3].snapshot == edited_custom && disk().last_applied == profile::Snapshot(),
        "Autosave records a real edit without importing absent keys from the running pipeline.");
  namespace preset_ui = runtime::preset_ui;
  using Scope = renodx::addons::dlss5::presets::Scope;
  Check(preset_ui::Apply({.scope = Scope::QUALITY, .settings = {{"NRIntensity", 1.f},
            {"NRMissingDepthPolicy", 2u}, {"NRDepthModelInput", 3u}}}, false, false, &error)
            && runtime::RequestedTemporalDepthPolicy() ==
                renodx::addons::dlss5::temporal_backend::DepthPolicy::FIXED_PLANE
            && !profile::Snapshot().contains("NRMissingDepthPolicy"),
        "A legacy preset still applies quality settings without reactivating DA2.");
  select(0);
  Check(!runtime::edit_reuse_enabled.load(), "An unmodified official template uses the disabled x2 default.");
  seed();

  const auto independent_preferences = [] {
    auto values = Json::object();
    for (const auto* key : {"NRAdaptiveTargetFPS", "NRDLSSSRQuality", "NRVideoSRQuality", "NRHdrPaperWhite",
                            "NRHdrBackend", "NRSourceEncoding", "NRSourcePrimaries", "NRVideoSRMode",
                            "NRIndependentFGDynamicTargetFps", "NRIndependentXeFGHighMultiplierPacing",
                            "NRStreamlineLimiter", "NRStreamlineLimitFps", "UiLanguage", "NROfficialCycleKey", "NRCustomCycleKey"}) {
      values[key] = {preset_ui::ReadSetting(key), Read(key)};
    }
    const auto& fullscreen = runtime::kSetFullscreenMode;
    values[fullscreen.key] = {fullscreen.Get(), Read(fullscreen.key)};
    return values;
  };
  Check(preset_ui::Apply({.scope = Scope::FULL,
                          .settings = {{"NRDLSSSRMode", 6u}, {"NRDLSSSRUnifiedRatio", true},
                                       {"NRDLSSSRGlobalRatio", 5000u}, {"NRDLSSSRRatioNativeAA", 5500u},
                                       {"NRDLSSSRQuality", 4u}, {"NRVideoSRQuality", 4u}, {"NRHdrPaperWhite", 187u},
                                       {"NRAdaptiveTargetFPS", 109.f}}},
                         true, false, &error), "Seed active and inactive reduced ratios and independent preferences.");
  const auto dormant_ratio = runtime::ReadPresentRestoreRaw("NRDLSSSRRatioNativeAA");
  Check(dormant_ratio == "5500", "The inactive Native AA ratio is explicitly present in the fixture.");
  const auto preferences = independent_preferences();
  for (int index = 0; index < 3; ++index) {
    select(index);
    const auto requested = profile::Snapshot();
    Check(requested.at("NRHookPoint") == (index == 0 ? 1u : 2u)
              && requested.at("NRResolutionScale") == (index == 0 ? .75f : index == 1 ? .67f : 1.f)
              && requested.at("NRPasses") == (index == 2 ? 2u : 1u) && requested.at("NeuralUplift") == true,
          "The three official Slots store the requested NR recipe before any per-frame fallback.");
    Check(requested.at("NRUnifiedDLSSSR") == true && requested.at("NRDLSSSRPreset") == 100u
              && requested.at("NRDLSSSRMode") == 0u && requested.at("NRDLSSSRUnifiedRatio") == true
              && requested.at("NRDLSSSRGlobalRatio") == 0u && requested.at("NRSceneFeed") == true
              && runtime::kSetIndependentFg.Get() == 1.f && runtime::kSetFgInput.Get() == 5.f
              && runtime::ReadPresentRestoreRaw("NRDLSSSRRatioNativeAA") == dormant_ratio
              && runtime::kSetAdaptiveTargetFps.Get() == 109.f && independent_preferences() == preferences,
          "An explicit profile selection applies SR, scene input and FG while preserving dormant ratios and independent preferences.");
    Check(runtime::LiteAutomaticRequested() == (index == 0), "Only the official Lite Slot owns the automatic stage fallback.");
    const auto expected_mode = index == 0 ? profile_sr::GameMode::BALANCED : profile_sr::GameMode::QUALITY;
    Check(profile_sr::ResolveRatio(profile_sr::GameMode::UNKNOWN, true).profile == expected_mode
              && profile_sr::ResolveRatio(profile_sr::Source::FFX, 3).profile == profile_sr::GameMode::UNKNOWN
              && profile_sr::ResolveRatio(profile_sr::Source::XESS, 103).profile == profile_sr::GameMode::UNKNOWN
              && runtime::ReadPresentRestoreRaw("NRDLSSSRMode") == "0",
          "Only the live automatic profile may recommend an SDK mode, without rewriting the game's saved quality.");
    if (index == 0) {
      namespace planner = renodx::addons::dlss5::stage_plan;
      using planner::Stage;
      using renodx::addons::dlss5::capability::Api;
      const auto before_sr = runtime::RequestedStagePlan(false, Api::DX12);
      const auto with_rr = runtime::RequestedStagePlan(true, Api::DX12);
      const auto group_size = [](const auto& plan, Stage stage, uint32_t width, uint32_t height) {
        uint32_t actual_width = 0, actual_height = 0;
        return plan.valid && plan.At(stage).count == 1 && plan.group_count == 1
            && runtime::ComputeNrGroupWorkingResolution(plan, plan.At(stage), 2048, 1024, 2048, 1024,
                                                        &actual_width, &actual_height)
            && actual_width == width && actual_height == height;
      };
      Check(group_size(before_sr, Stage::RENDER, 1536, 768) && !planner::UsesLitePresent(before_sr),
            "Lite uses one Before SR pass at 75 percent when the game SR input can be used.");
      Check(with_rr.requested[0] == Stage::RENDER && planner::UsesLitePresent(with_rr)
                && group_size(with_rr, Stage::PRESENT, 1024, 512) && profile::Snapshot() == requested,
            "Ray reconstruction uses one Lite Present pass at 50 percent without changing the saved Before SR request.");
      runtime::kSetResolutionScale.Commit(.625f);
      Check(!runtime::LiteAutomatic() && !planner::UsesLitePresent(runtime::RequestedStagePlan(true, Api::DX12)),
            "A manual scale immediately stops the Lite fallback, even before the Slot observes the edit.");
      profile::Observe();
      settle();
      Check(!runtime::LiteAutomaticRequested() && disk().slots[0].overrides.at("NRResolutionScale") == .625f,
            "The manual working scale belongs to the Lite override.");
      Check(profile_sr::profile_mode.load() == profile_sr::GameMode::BALANCED,
            "Changing the NR working scale does not cancel the independent SR recommendation.");
      commit(runtime::kSetResolutionScale, .75f);
      settle();
      Check(runtime::LiteAutomatic() && !disk().slots[0].overrides.contains("NRResolutionScale"),
            "Returning to the Lite scale clears only its override and restores automatic placement.");
    }
    commit(runtime::kSetIntensity, 0.25f + static_cast<float>(index) * 0.125f);
    commit(runtime::kSetPassStage[2], static_cast<float>(index + 1));
    commit(*runtime::preset_ui::FindSetting("NRPass4ResolutionMode"), static_cast<float>(index));
    commit(*runtime::preset_ui::FindSetting("NRPass4ResolutionScale"), 0.5f + static_cast<float>(index) * 0.125f);
    commit(runtime::kSetEditReuse, index == 1 ? 1.f : 0.f);
    settle();
  }
  commit(runtime::kSetIntensity, 0.5625f);
  settle(false);
  Check(!profile::dirty && disk().slots[2].overrides["NRIntensity"] == 0.5625f,
        "Automatic debounce saves edits through real worker without urgent scheduling.");
  commit(runtime::kSetIntensity, 0.5f);
  settle();
  for (int index = 0; index < 3; ++index) {
    select(index);
    Check(profile::Snapshot()["NRIntensity"] == 0.25f + static_cast<float>(index) * 0.125f,
          "Official switches preserve each Slot's independent override.");
    Check(profile::Snapshot()["NRPass4Stage"] == index + 1,
          "Each official Slot preserves its independent inactive pass stage.");
    Check(profile::Snapshot()["NRPass4ResolutionMode"] == index
              && profile::Snapshot()["NRPass4ResolutionScale"] == 0.5f + static_cast<float>(index) * 0.125f,
          "Each official Slot preserves inactive pass resolution overrides.");
    Check(profile::Snapshot()["NREditReuse"] == (index == 1),
          "Official Slot switching restores the persisted x2 request for each Slot.");
  }
  commit(runtime::kSetStackPasses, 1.f);
  commit(runtime::kSetPassPreset[2], 2.f);
  commit(runtime::kSetPassStage[2], 3.f);
  commit(runtime::kSetPassIntensity[2], 0.375f);
  commit(runtime::kSetEditReuse, 1.f);
  settle();
  const auto captured = profile::Snapshot();
  Check(profile::active == 2 && captured["NREditReuse"] == true
            && disk().slots[2].overrides.value("NREditReuse", false),
        "Editing x2 before custom capture saves the active official Max override too.");
  Check(captured["NRPasses"] == 1 && captured["NRPass4Preset"] == 2 && captured["NRPass4Intensity"] == 0.375f
            && captured["NRPass4Stage"] == 3,
        "Snapshot retains settings for disabled Pass 4.");
  for (int index = 3; index < 6; ++index) {
    profile::Assign(index, captured, true);
    settle();
    Check(profile_sr::profile_mode.load() == profile_sr::GameMode::UNKNOWN,
          "A Custom Slot does not inherit the prior official profile's fallback.");
    Check(profile::state.slots[index].populated && profile::state.slots[index].snapshot == captured,
          "Custom capture stores complete configuration under fixed ID.");
    // The production rename button has no callable data action; reproduce only
    // its state mutation and Changed call, without claiming UI interaction.
    const auto before = profile::state;
    profile::state.slots[index].name = "Name 123";
    profile::undo = {.before = before, .after = profile::state, .previous_active = profile::active, .available = true};
    profile::Changed(true);
    settle();
    Check(profile::state.slots[index].snapshot == captured
              && profile::state.selected == data::SLOT_IDS[index], "Rename preserves custom identity and snapshot.");
  }
  for (int index = 0; index < 6; ++index) {
    select(index);
    Check(profile::Snapshot()["NRPass4Stage"] == (index < 3 ? index + 1 : 3),
          "All six Slots restore their persisted stage selection.");
    Check(profile::Snapshot()["NRPass4ResolutionMode"] == (index < 3 ? index : 2)
              && profile::Snapshot()["NRPass4ResolutionScale"] == (index < 3 ? 0.5f + static_cast<float>(index) * 0.125f : 0.75f),
          "All six Slots restore inactive pass resolution mode and scale.");
    const bool expected_reuse = index != 0;
    std::printf("x2 profile slot=%d current=%s expected=%s\n", index,
                runtime::edit_reuse_enabled.load() ? "true" : "false", expected_reuse ? "true" : "false");
    Check(profile::Snapshot()["NREditReuse"] == expected_reuse,
          "All six Slots restore their saved official or captured custom x2 request.");
  }
  Check(disk().slots[5].snapshot["NRPass4Preset"] == 2, "Real worker persists disabled pass selection.");

  seed();
  select(0);
  commit(runtime::kSetIntensity, 0.375f);
  profile::Request(profile::Action::SWITCH, 1);
  settle();
  Check(profile::active == 1 && disk().slots[0].overrides["NRIntensity"] == 0.375f,
        "Switch waits for pending edits to save before applying next official Slot.");

  seed();
  select(0);
  commit(runtime::kSetIntensity, 0.25f);
  settle();
  select(2);
  commit(runtime::kSetIntensity, 0.625f);
  settle();
  profile::Request(profile::Action::UNDO);
  settle();
  Check(profile::Snapshot()["NRIntensity"] == 0.625f, "Undo selection preserves later Setting commit.");
  Check(profile::active == -1 && profile::state.selected.empty(), "Undo with later edit detaches association.");
  Check(profile::state.slots[2].overrides["NRIntensity"] == 0.625f, "Undo preserves edited target Slot data.");

  seed();
  select(1);
  commit(runtime::kSetIntensity, 0.375f);
  settle();
  select(0);
  commit(runtime::kSetIntensity, 0.25f);
  commit(*runtime::preset_ui::FindSetting("NRPass4ResolutionMode"), 2.f);
  commit(*runtime::preset_ui::FindSetting("NRPass4ResolutionScale"), 0.5f);
  settle();
  const auto before_restore = profile::state;
  profile::Request(profile::Action::RESTORE, 0);
  settle();
  Check(profile::state.slots[0].overrides.empty(), "Restore clears current official overrides.");
  Check(profile::Snapshot()["NRPass4ResolutionMode"] == 0u && profile::Snapshot()["NRPass4ResolutionScale"] == 1.f,
        "Official restore resets inactive pass resolution to inherited defaults.");
  Check(profile::state.slots[1].overrides == before_restore.slots[1].overrides,
        "Restore leaves another official Slot's override untouched.");
  profile::Request(profile::Action::UNDO);
  settle();
  Check(profile::state.slots[0].overrides == before_restore.slots[0].overrides
            && profile::Snapshot()["NRIntensity"] == 0.25f, "Undo restore recovers personal override and running value.");
  Check(profile::Snapshot()["NRPass4ResolutionMode"] == 2u && profile::Snapshot()["NRPass4ResolutionScale"] == 0.5f,
        "Undo restore recovers inactive pass resolution mode and scale.");

  seed();
  select(0);
  const auto before_failure = encoded(profile::state);
  const auto running_before_failure = profile::Snapshot();
  profile::state.slots[1].overrides["NRIntensity"] = 0.125f;
  const auto target_before_failure = encoded(profile::state);
  failed_key = "NRIntensity";
  std::optional<bool> failed_completion;
  profile::Request(profile::Action::SWITCH, 1, nullptr,
                   [&](bool success) { failed_completion = success; });
  Check(WasWritten("NRIntensity"), "Apply failure injection reaches real configuration writer.");
  failed_key.clear();
  settle();
  Check(failed_completion == false, "Profile apply error is reported to the external request.");
  Check(encoded(profile::state) == target_before_failure && profile::active == 0,
        "Failed Apply does not publish target Slot state or selection.");
  Check(profile::Snapshot() == running_before_failure, "Failed Apply preserves runtime snapshot.");
  Check(encoded(disk()) == before_failure, "Failed Apply does not publish manifest.");

  seed();
  select(0);
  const auto before_save_failure = disk();
  const auto failed_path = profile::storage_path;
  auto lock_path = failed_path;
  lock_path += L".lock";
  {
    renodx::addons::dlss5::presets::internal::Handle held(CreateFileW(
        lock_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    if (held.value == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot acquire failure-injection storage lock.");
    commit(runtime::kSetIntensity, 0.625f);
    std::optional<bool> failed_save_completion;
    profile::Request(profile::Action::SWITCH, 2, nullptr,
                     [&](bool success) { failed_save_completion = success; });
    settle();
    Check(failed_save_completion == false, "Storage failure cancels and acknowledges queued external request.");
    Check(profile::save_failed && profile::dirty && profile::active == 0,
          "Pending save failure blocks queued profile switch.");
    Check(profile::pending_action == profile::Action::NONE, "Failed save cancels queued switch.");
    Check(encoded(disk()) == encoded(before_save_failure), "Failed save preserves disk state.");
    for (int iteration = 0; iteration < 3; ++iteration) profile::Tick();
    Check(profile::active == 0 && !profile::Busy(), "Tick never resumes failed switch or silently retries.");
  }
  profile::Schedule(true);
  settle();
  Check(!profile::save_failed && !profile::dirty && profile::active == 0, "Explicit retry saves edits without reviving cancelled switch.");

  // A coalescing worker may publish an earlier revision before its next write
  // fails. Completion must retain that proven disk revision for a safe retry.
  {
    auto persisted = disk();
    const auto previous_revision = profile::state.revision;
    Check(data::Write(profile::storage_path, &persisted, persisted.revision, profile::Validate, &error),
          "Prepare a successfully published intermediate revision.");
    profile::dirty = true;
    ++profile::serial;
    {
      std::unique_lock lock(profile::worker.mutex);
      profile::worker.pending = profile::state;
      profile::worker.pending.revision = persisted.revision;
      profile::worker.loading = false;
      profile::worker.error = "Synthetic second coalesced write failed.";
      profile::worker.ready = true;
    }
    profile::Tick();
    Check(profile::state.revision == previous_revision + 1 && profile::dirty && profile::save_failed,
          "Failed later write keeps intermediate disk revision and unsaved status.");
    profile::Schedule(true);
    settle();
    Check(!profile::save_failed && !profile::dirty && disk().revision == persisted.revision + 1,
          "Retry after a partially successful coalesced save uses the proven revision.");
  }

  // Synchronous identity-write failure has no worker completion to cancel the
  // action. Keep this regression separate from the asynchronous disk failure.
  {
    const auto saved_identity = Read("ProfileGameId");
    Check(WritePrivateProfileStringA(runtime::kConfigSection, "ProfileGameId", nullptr, ini_path.c_str()) != FALSE,
          "Prepare missing private identity for failure injection.");
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
    failed_key = "ProfileGameId";
    commit(runtime::kSetIntensity, 0.5f);
    profile::Request(profile::Action::SWITCH, 1);
    profile::Tick();
    Check(profile::save_failed && profile::active == 0, "Identity save error blocks profile switch.");
    Check(profile::pending_action == profile::Action::NONE, "Identity save error cancels queued switch without worker completion.");
    failed_key.clear();
    Check(WritePrivateProfileStringA(runtime::kConfigSection, "ProfileGameId", saved_identity.c_str(), ini_path.c_str()) != FALSE,
          "Restore synthetic identity after failure injection.");
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
    profile::Schedule(true);
    settle();
  }

  // Exercise the production load-completion branch with a real disk-read result.
  // Avoid Initialize's executable identity hashing so all paths/IDs remain synthetic.
  const auto restart_state = disk();
  const auto restart_running = profile::Snapshot();
  const auto load_result = [&](const data::State& saved) {
    if (profile::Busy()) throw std::runtime_error("Load completion requires idle worker.");
    profile::loaded = false;
    {
      std::unique_lock lock(profile::worker.mutex);
      profile::worker.result = saved;
      profile::worker.id = profile::game_id;
      profile::worker.path = profile::storage_path;
      profile::worker.loading = true;
      profile::worker.relocated = false;
      profile::worker.error.clear();
      profile::worker.ready = true;
    }
    profile::Tick();
  };
  {
    auto sparse = restart_state;
    const auto* key = runtime::kSetAdaptiveResourceStrategy.key;
    sparse.slots[1] = {.populated = true, .template_version = 4, .snapshot = {{"NRMotionEstimator", 0u}}};
    sparse.slots[2] = {.populated = true, .template_version = 4, .snapshot = {{"NRPresentGuides", 2u}}};
    sparse.slots[3] = {.populated = true, .snapshot = {{"NRIntensity", .75f}}};
    sparse.slots[4] = {.populated = true, .template_version = 4, .snapshot = {{"NRIntensity", .75f}}};
    load_result(sparse);
    const auto& old_balanced = profile::state.slots[1];
    Check(old_balanced.overrides.empty() && profile::HasOverrides(old_balanced)
              && profile::ResolveSlot(1, old_balanced).at("NRMotionEstimator") == 0u
              && !profile::HasOverrides(profile::state.slots[2]),
          "Restore is available before applying an old motion override, but not for archived guides alone.");
    Check(profile::state.slots[3].snapshot == sparse.slots[3].snapshot && profile::state.slots[4].snapshot.at(key) == 0u
              && profile::Snapshot() == restart_running,
          "Reload keeps a sparse pipeline Slot sparse and restores the old resource policy only on the legacy Slot.");
  }
  load_result(restart_state);
  Check(profile::active == 0 && profile::Snapshot() == restart_running, "Restart matching snapshot associates without applying.");
  commit(runtime::kSetIntensity, 0.75f);
  settle();
  const auto changed_running = profile::Snapshot();
  const auto before_restart_ini = Bytes();
  const auto before_restart_writes = writes.size();
  load_result(restart_state);
  Check(profile::active == -1 && profile::Snapshot() == changed_running && Bytes() == before_restart_ini
            && writes.size() == before_restart_writes, "Restart mismatched snapshot never reapplies saved settings.");

  seed();
  select(0);
  commit(runtime::kSetIntensity, 0.25f);
  settle();
  auto before_upgrade = profile::state.slots[0].overrides;
  auto& legacy_lite = profile::state.slots[0];
  legacy_lite.template_version = 4;
  legacy_lite.snapshot = {{"NRIntensity", .25f}, {"NRMotionEstimator", 0u}, {"NRPresentGuides", 1u}};
  before_upgrade["NRMotionEstimator"] = 0u;
  profile::defaults_snapshot["NRIntensity"] = 0.875f;
  profile::defaults_snapshot["NRPass4Intensity"] = 0.5f;
  select(0);
  select(1);
  select(0);
  Check(profile::state.slots[0].overrides == before_upgrade && profile::Snapshot()["NRIntensity"] == 0.25f
            && profile::Snapshot()["NRPass4Intensity"] == 0.5f && runtime::kSetMotionEstimator.Get() == 0.f
            && disk().slots[0].snapshot.at("NRPresentGuides") == 1u,
        "An explicit upgrade keeps the old estimator through reselection, still inheriting untouched model defaults.");
  const auto before_unknown = profile::Snapshot();
  const auto before_future = encoded(profile::state);
  profile::state.slots[1].template_version = data::TEMPLATE_VERSION + 1;
  const auto future_state = encoded(profile::state);
  profile::Request(profile::Action::SWITCH, 1);
  settle();
  Check(encoded(profile::state) == future_state && profile::Snapshot() == before_unknown && profile::active == 0,
        "Future template version rejects Resolve without publishing target state.");
  profile::state.slots[1].template_version = before_future["slots"]["official_balanced"]["template_version"].get<uint32_t>();
  profile::state.slots[1].overrides["UnknownProfileField"] = 1;
  const auto unknown_state = encoded(profile::state);
  profile::Request(profile::Action::SWITCH, 1);
  settle();
  Check(encoded(profile::state) == unknown_state && profile::Snapshot() == before_unknown && profile::active == 0,
        "Unknown official setting is rejected without dropping data or applying.");
  profile::state.slots[1].overrides.erase("UnknownProfileField");
  const auto custom_before = encoded(profile::state);
  profile::Assign(4, {{"UnknownProfileField", 1}}, true);
  Check(encoded(profile::state) == custom_before, "Unknown custom capture is rejected.");

  const bool previous_unusable = runtime::present_unusable.exchange(true);
  const Json present_settings{{"NRHookPoint", runtime::kHookPresent}};
  const auto before_present = profile::Snapshot();
  const auto before_present_ini = Bytes();
  const auto before_present_writes = writes.size();
  const auto present_rows = runtime::preset_ui::Preview(
      {.scope = renodx::addons::dlss5::presets::Scope::FULL, .settings = present_settings}, false);
  Check(std::any_of(present_rows.begin(), present_rows.end(), [](const auto& row) {
          return row.key == "NRHookPoint" && std::string_view(row.status) == "Unavailable in current environment"
              && !row.capability_reason.empty();
        }), "Preview reports the shared capability reason for an unavailable Present request.");
  Check(!profile::ApplySnapshot(present_settings, &error), "ApplySnapshot rejects unsupported Present request.");
  Check(profile::Snapshot() == before_present && Bytes() == before_present_ini && writes.size() == before_present_writes,
        "Unsupported Present request preserves configuration and runtime.");
  runtime::present_unusable.store(previous_unusable);

  seed();
  select(0);
  const auto before_external = profile::state.slots[0].overrides;
  Check(WritePrivateProfileStringA(runtime::kConfigSection, "NRIntensity", "0.8125", ini_path.c_str()) != FALSE,
        "External configuration fixture write succeeds.");
  WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
  runtime::LoadConfiguration();
  // Force observation even if LoadConfiguration does not increment the epoch.
  runtime::profile_commit_epoch.fetch_add(1, std::memory_order_relaxed);
  profile::Observe();
  profile::Tick();
  Check(profile::active == -1 && profile::state.selected.empty(), "External configuration reload detaches active profile.");
  Check(profile::state.slots[0].overrides == before_external, "External reload does not rewrite official overrides.");
  settle();

  // Supply only the SDK answer. Profile selection, manual commits and
  // the native callback below all use the same paths as the player.
  const auto check_sr_answer = [&](profile_sr::GameMode fallback, profile_sr::RenderExtent expected,
                                   int game = -1, int manual = -1) {
    constexpr profile_sr::RenderExtent display{3840, 2160};
    constexpr profile_sr::RenderExtent performance{1920, 1080};
    const int sdk_mode = game >= 0 ? game : fallback < profile_sr::GameMode::COUNT ? static_cast<int>(fallback) : manual;
    profile_sr::RenderExtent original{};
    const auto mode = profile_sr::GameModeFor(profile_sr::Source::NATIVE, static_cast<uint32_t>(game));
    const auto selection = profile_sr::ResolveRatio(mode, game < 0);
    const auto epoch = runtime::profile_commit_epoch.load();
    const auto count = writes.size();
    renodx::addons::dlss5::bridge::OwnedParameters map;
    map.Set(NVSDK_NGX_Parameter_Width, display.width);
    map.Set(NVSDK_NGX_Parameter_Height, display.height);
    if (game >= 0) map.Set(NVSDK_NGX_Parameter_PerfQualityValue, game);
    unsigned calls = 0;
    const auto before = profile_sr::SizeQuerySnapshot(profile_sr::Source::NATIVE).size_queries;
    const auto result = profile_sr::native_resolution::GetOptimalSettings(&map, [&](auto* args) {
      ++calls;
      int requested = -1;
      const auto read = args->Get(NVSDK_NGX_Parameter_PerfQualityValue, &requested);
      Check(requested == sdk_mode, "The actual profile request reaches the SDK callback.");
      if (NVSDK_NGX_FAILED(read)) return NVSDK_NGX_Result_FAIL_InvalidParameter;
      switch (requested) {
        case NVSDK_NGX_PerfQuality_Value_MaxPerf: original = performance; break;
        case NVSDK_NGX_PerfQuality_Value_Balanced: original = {2227, 1253}; break;
        case NVSDK_NGX_PerfQuality_Value_MaxQuality: original = {2560, 1440}; break;
        case NVSDK_NGX_PerfQuality_Value_DLAA: original = display; break;
        default: return NVSDK_NGX_Result_FAIL_InvalidParameter;
      }
      args->Set(NVSDK_NGX_Parameter_OutWidth, original.width);
      args->Set(NVSDK_NGX_Parameter_OutHeight, original.height);
      args->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width, 1280u);
      args->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height, 720u);
      args->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width, display.width);
      args->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height, display.height);
      return NVSDK_NGX_Result_Success;
    });
    const auto receipt = profile_sr::SizeQuerySnapshot(profile_sr::Source::NATIVE);
    profile_sr::RenderExtent actual{};
    int quality = -1;
    const bool declared = NVSDK_NGX_SUCCEED(map.Get(NVSDK_NGX_Parameter_PerfQualityValue, &quality));
    Check(calls == 1 && NVSDK_NGX_FAILED(map.Get(NVSDK_NGX_EParameter_PerfQualityValue, &quality))
              && runtime::profile_commit_epoch.load() == epoch && writes.size() == count,
          "A single SDK call cannot leak the temporary quality or write to the player's configuration.");
    if (sdk_mode < 0) {
      Check(result == NVSDK_NGX_Result_FAIL_InvalidParameter && !declared && receipt.size_queries == before
                && selection.profile == profile_sr::GameMode::UNKNOWN,
            "An unconfigured Custom Slot does not supply an inherited quality or record a rejected query.");
      return;
    }
    Check(NVSDK_NGX_SUCCEED(result) && NVSDK_NGX_SUCCEED(map.Get(NVSDK_NGX_Parameter_OutWidth, &actual.width))
              && NVSDK_NGX_SUCCEED(map.Get(NVSDK_NGX_Parameter_OutHeight, &actual.height))
              && actual == expected && declared == (game >= 0) && quality == game
              && selection.profile == fallback && receipt.size_profile == fallback && receipt.size_mode == game
              && receipt.size_queries == before + 1 && receipt.original == original && receipt.returned == actual,
          ("The active Slot resolves a bounded NGX answer without changing game or saved intent: "
              + profile::state.selected + " / " + std::to_string(expected.width) + "x" + std::to_string(expected.height)).c_str());
  };

  // Cycle is the real hotkey boundary, reusing the disk-backed action worker.
  seed();
  Check(profile::Cycle(false), "Unassociated official Cycle starts with Lite.");
  settle();
  Check(profile::active == 0 && disk().selected == "official_lite", "Official Cycle really applies and persists Lite.");
  check_sr_answer(profile_sr::GameMode::BALANCED, {2227, 1253});
  check_sr_answer(profile_sr::GameMode::UNKNOWN, {3840, 2160}, NVSDK_NGX_PerfQuality_Value_DLAA);
  runtime::kSetIntensity.Commit(0.625f);
  profile::Observe();
  settle();
  const auto lite_edited = profile::Snapshot();
  const auto overrides_before_cycle = profile::state.slots[0].overrides;
  Check(profile::Cycle(false), "Official Cycle advances from current official profile.");
  settle();
  Check(profile::active == 1 && profile::state.slots[0].overrides == overrides_before_cycle,
        "Cycle preserves autosaved outgoing official overrides.");
  check_sr_answer(profile_sr::GameMode::QUALITY, {2560, 1440});
  profile::Request(profile::Action::UNDO);
  settle();
  Check(profile::active == 0 && profile::Snapshot() == lite_edited, "Cycle Undo restores outgoing profile and edited values.");
  check_sr_answer(profile_sr::GameMode::BALANCED, {2227, 1253});
  select(2);
  check_sr_answer(profile_sr::GameMode::QUALITY, {2560, 1440});
  check_sr_answer(profile_sr::GameMode::UNKNOWN, {1920, 1080}, NVSDK_NGX_PerfQuality_Value_MaxPerf);
  Check(runtime::CommitSrResolution(0, 7500, &error), "Apply a personal resolution through the SR menu action.");
  settle();
  check_sr_answer(profile_sr::GameMode::UNKNOWN, {2880, 1620}, -1, NVSDK_NGX_PerfQuality_Value_MaxQuality);
  select(0);
  check_sr_answer(profile_sr::GameMode::BALANCED, {2227, 1253});
  select(2);
  Check(disk().slots[2].overrides.at("NRDLSSSRGlobalRatio") == 7500u, "Max retained the exact personal ratio.");
  check_sr_answer(profile_sr::GameMode::UNKNOWN, {2880, 1620}, -1, NVSDK_NGX_PerfQuality_Value_MaxQuality);
  Check(runtime::CommitSrResolution(0, 0, &error), "Restore Auto through the SR menu action.");
  settle();
  Check(!disk().slots[2].overrides.contains("NRDLSSSRGlobalRatio"), "Auto clears only the personal size override.");
  check_sr_answer(profile_sr::GameMode::QUALITY, {2560, 1440});
  Check(profile::Cycle(false), "Official Cycle wraps Max to Lite.");
  settle();
  Check(profile::active == 0, "Official wrap applies Lite.");
  const auto before_empty_cycle = profile::Snapshot();
  const auto state_before_empty_cycle = encoded(profile::state);
  Check(!profile::Cycle(true) && !profile::notice.empty(), "All-empty custom Cycle reports feedback.");
  Check(profile::Snapshot() == before_empty_cycle && encoded(profile::state) == state_before_empty_cycle,
        "All-empty custom Cycle keeps running configuration and saved state.");
  profile::Assign(3, {{"NRIntensity", 0.25f}});
  settle();
  profile::Assign(5, {{"NRIntensity", 0.75f}});
  settle();
  profile::capability_validator = [](const Json& proposed, std::string* error) {
    if (proposed["NRIntensity"] != 0.25f) return true;
    *error = "Synthetic unsafe custom candidate.";
    return false;
  };
  Check(profile::Cycle(true), "Custom Cycle skips unsafe and empty slots.");
  settle();
  Check(profile::active == 5 && profile::Snapshot()["NRIntensity"] == 0.75f, "Custom Cycle applies next safe nonempty slot.");
  check_sr_answer(profile_sr::GameMode::UNKNOWN, {});
  profile::capability_validator = [](const Json&, std::string*) { return false; };
  const auto before_unsafe_cycle = profile::Snapshot();
  const auto undo_before_unsafe_cycle = profile::undo.running_before;
  Check(!profile::Cycle(true) && !profile::notice.empty(), "All-unsafe custom Cycle reports rejection.");
  Check(!profile::ApplySnapshot({{"NRIntensity", 0.5f}}, &error)
            && profile::Snapshot() == before_unsafe_cycle && profile::undo.running_before == undo_before_unsafe_cycle,
        "ApplySnapshot capability failure preserves settings and previous Undo.");
  profile::capability_validator = [](const Json&, std::string*) -> bool { throw std::runtime_error("Synthetic capability failure."); };
  Check(!profile::Cycle(false) && !profile::ApplySnapshot({{"NRIntensity", 0.5f}}, &error),
        "Throwing capability callback cannot apply or escape the action boundary.");
  profile::capability_validator = {};
  profile::interaction_busy = [] { return true; };
  Check(!profile::Cycle(false) && !profile::Cycle(true), "Import/dialog ownership excludes both Cycle paths.");
  profile::interaction_busy = {};
  profile::slot_task = profile::SlotTask::IMPORT;
  Check(!profile::Cycle(false), "Queued slot import excludes Cycle.");
  profile::slot_task = profile::SlotTask::NONE;
  profile::reset.phase = profile::ResetPhase::FLUSH;
  Check(!profile::Cycle(false), "Reset excludes Cycle.");
  profile::reset = {};
  profile::first_install.pending = true;
  Check(!profile::Cycle(false), "First-install transaction excludes Cycle.");
  profile::first_install = {};
  {
    std::unique_lock lock(profile::worker.mutex);
    profile::worker.busy = true;
  }
  Check(!profile::Cycle(false), "Busy storage excludes Cycle.");
  {
    std::unique_lock lock(profile::worker.mutex);
    profile::worker.busy = false;
  }
  // Delay application behind the real dirty flush, then revoke capability.
  profile::dirty = true;
  ++profile::serial;
  Check(profile::Cycle(false) && profile::pending_action == profile::Action::SWITCH,
        "Dirty Cycle queues Request behind outgoing autosave.");
  profile::capability_validator = [](const Json&, std::string*) { return false; };
  settle();
  Check(profile::active == 5 && profile::Snapshot() == before_unsafe_cycle,
        "Capability is rechecked after asynchronous flush and failure keeps current profile.");
  check_sr_answer(profile_sr::GameMode::UNKNOWN, {});
  profile::capability_validator = {};
  Check(profile::Cycle(false), "Official Cycle from a custom association starts Lite.");
  settle();
  Check(profile::active == 0, "Cross-family official Cycle selects Lite.");

  check_sr_answer(profile_sr::GameMode::BALANCED, {2227, 1253});
  profile::Assign(4, {{"NRDLSSSRMode", 6u}});
  settle();
  select(4);
  check_sr_answer(profile_sr::GameMode::UNKNOWN, {3840, 2160}, -1, NVSDK_NGX_PerfQuality_Value_DLAA);
  select(0);
  check_sr_answer(profile_sr::GameMode::BALANCED, {2227, 1253});

  #include "profile_first_install_cases.hpp"
  #include "profile_reset_cases.hpp"

  const auto* strategy_key = runtime::kSetAdaptiveResourceStrategy.key;
  seed();
  runtime::kSetAdaptiveResourceStrategy.Commit(0.f);
  profile::Assign(3, profile::Snapshot(), true);
  settle();
  commit(runtime::kSetIntensity, .413f);
  settle();
  const auto default_strategy = disk();
  Check(default_strategy.last_applied.at(strategy_key) == 0 && default_strategy.slots[3].snapshot.at(strategy_key) == 0,
        "Default strategy stays explicit through production autosave");
  std::cout << "RESOURCE_STRATEGY_V060_PATH default " << profile::game_id << '\n';

  seed();
  select(0);
  commit(runtime::kSetAdaptiveResourceStrategy, 1.f);
  settle();
  profile::Assign(3, profile::Snapshot());
  settle();
  commit(runtime::kSetAdaptiveResourceStrategy, 2.f);
  settle();
  profile::Assign(4, profile::Snapshot());
  settle();
  commit(runtime::kSetAdaptiveResourceStrategy, 3.f);
  settle();
  profile::Assign(5, profile::Snapshot(), true);
  settle();
  const auto explicit_strategy = disk();
  Check(explicit_strategy.last_applied.at(strategy_key) == 3 && explicit_strategy.slots[0].overrides.at(strategy_key) == 3
            && explicit_strategy.slots[3].snapshot.at(strategy_key) == 1
            && explicit_strategy.slots[4].snapshot.at(strategy_key) == 2
            && explicit_strategy.slots[5].snapshot.at(strategy_key) == 3,
        "All spare strategies round-trip through saved snapshots and official overrides");
  const auto explicit_strategy_id = profile::game_id;
  select(3);
  Check(runtime::kSetAdaptiveResourceStrategy.Get() == 1.f, "Switching profiles restores the saved resource strategy");
  profile::Request(profile::Action::UNDO);
  settle();
  Check(runtime::kSetAdaptiveResourceStrategy.Get() == 3.f, "Undo restores the previous resource strategy");
  std::cout << "RESOURCE_STRATEGY_V060_PATH explicit " << explicit_strategy_id << '\n';

  // Finish all real writes before restoring fixture configuration/environment.
  profile::active = -1;
  profile::state.selected.clear();
  profile::loaded = false;
  failed_key.clear();
  Check(profile::ApplySnapshot(original_configuration, &error), "Restore configuration after profile integration cases.");
  failed_key = original_failed_key;
  profile::capability_validator = original_capability_validator;
  profile::interaction_busy = original_interaction_busy;
};
