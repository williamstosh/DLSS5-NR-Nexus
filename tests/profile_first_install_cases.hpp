/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Included inside RunProfileRuntimeCases; only synthetic INI and profile paths.
{
  using Evidence = profile::FirstInstallEvidence;
  const auto supported = [](const Json&, std::string*) { return true; };
  const auto prepare = [&]() {
    seed();
    profile::fresh_storage = true;
    Check(!data::MigrateEditAccumulation(&profile::state, profile::defaults_snapshot, profile::Validate)
              && !profile::dirty && profile::state.revision == 0
              && profile::state.slots[1].snapshot.empty() && profile::state.slots[1].overrides.empty(),
          "Accumulation migration leaves clean storage available for first-install Balanced.");
    for (const auto* key : {"ProfileGameId", "ProfileBalancedInitialized"}) {
      Check(WritePrivateProfileStringA(runtime::kConfigSection, key, nullptr, ini_path.c_str()) != FALSE,
            "Clear only synthetic initialization metadata.");
    }
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
  };
  {
    const auto saved_ini = Bytes();
    const auto write_ini = [&](const std::string& contents) {
      WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
      {
        std::ofstream file(ini_path, std::ios::binary | std::ios::trunc);
        file << contents;
        if (!file) throw std::runtime_error("Cannot write synthetic Balanced-defaults fixture.");
      }
      WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
      runtime::LoadConfiguration();
    };
    const std::string existing = std::string("[") + runtime::kConfigSection + "]\r\nConfigVersion="
        + std::to_string(runtime::kConfigVersion) + "\r\n";
    const auto saved_api = runtime::stage_source_api.exchange(renodx::addons::dlss5::capability::Api::VULKAN);
    const bool saved_present_ready = runtime::temporal_vulkan_present_ready.exchange(true);
    const auto registered = profile::Snapshot(true);
    const auto balanced = data::Template(1, registered);
    const auto balanced_picture = [&]() {
      return runtime::preset_ui::ReadSetting("NRHookPoint") == balanced.at("NRHookPoint")
          && runtime::preset_ui::ReadSetting("NRPreset") == balanced.at("NRPreset")
          && runtime::preset_ui::ReadSetting("NRResolutionScale") == balanced.at("NRResolutionScale");
    };
    if (!SetEnvironmentVariableW(L"LOCALAPPDATA", (root / L"startup").c_str())) {
      throw std::runtime_error("Cannot isolate the startup profile fixtures.");
    }
    const auto load_unbound = [&] {
      seed();
      write_ini("[OTHER.ADDON]\r\nPersistent=17\r\n");
      Check(runtime::first_install_evidence == Evidence::PROVEN_EMPTY && balanced_picture()
                && runtime::kSetIndependentFg.Get() == 0.f && runtime::kSetUnifiedDlssSr.Get() == 0.f,
            "A clean INI cannot arm SR or FG before ownership of existing profiles is known.");
      profile::loaded = false;
      Check(!profile::StartBoundLoad(), "Device startup cannot search for an unbound profile.");
      profile::Initialize();
      settle(false);
      Check(profile::loaded && profile::writable, "The real worker read the isolated unbound profile directory.");
    };
    seed();
    {
      auto foreign = profile::state;
      foreign.owner = "other-game";
      std::ofstream manifest(profile::storage_path, std::ios::binary);
      manifest << encoded(foreign).dump();
      manifest.close();
      if (!manifest) throw std::runtime_error("Cannot create other-game profile.");
    }
    load_unbound();
    Check(profile::fresh_storage && runtime::CurrentFirstInstallEvidence() == Evidence::PROVEN_EMPTY,
          "Another game's profile and unused directories leave this game eligible.");
    runtime::kSetIntensity.Commit(.8125f);
    Check(!profile::TryInitializeBalanced(runtime::CurrentFirstInstallEvidence(), supported)
              && runtime::kSetIntensity.Get() == .8125f && !runtime::ReadPresentRestoreRaw("ProfileBalancedInitialized"),
          "An NR edit before the device is ready cancels first-install application.");
    load_unbound();
    runtime::kSetFgInput.Commit(0.f);
    Check(!profile::TryInitializeBalanced(runtime::CurrentFirstInstallEvidence(), supported)
              && runtime::ReadPresentRestoreRaw("NRFrameGenerationInput") == "0"
              && !runtime::ReadPresentRestoreRaw("ProfileBalancedInitialized"),
          "A manual FG input during discovery is not replaced by Auto.");
    load_unbound();
    const auto saved_runtime = runtime::vk::runtime;
    runtime::vk::runtime = {.device = reinterpret_cast<VkDevice>(uintptr_t{0xCA9108})};
    Check(profile::TryInitializeBalanced(runtime::CurrentFirstInstallEvidence(), supported),
          "The worker can confirm a new game even when other profiles already exist.");
    settle();
    const auto installed = disk();
    const auto installed_path = profile::storage_path;
    Check(profile::active == 1 && renodx::addons::dlss5::sr::profile_mode.load() == renodx::addons::dlss5::sr::GameMode::QUALITY
              && installed.selected == data::SLOT_IDS[1]
              && installed.last_applied == profile::Snapshot() && installed.slots[1].overrides.empty()
              && profile::notice == "Restart required",
          "Deferred first use saves a complete Balanced request and reports the need to restart.");
    for (const auto& [key, value] : balanced.items()) {
      Check(runtime::preset_ui::ReadSetting(key) == value, ("Fresh Balanced request: " + key).c_str());
    }
    const auto raw = runtime::ReadFgRouteRaw();
    const auto intent = runtime::ReadFgRouteIntent();
    const auto rate = renodx::addons::dlss5::fg_route_config::MfgRate(raw);
    Check(intent.ImplicitXeSS() && static_cast<uint32_t>(intent.input) == 5u && rate.implicit_auto && rate.dynamic,
          "A fresh request keeps implicit XeSS-FG and Auto input and cadence for runtime adaptation.");
    const auto custom = profile::CaptureCurrentSlot();
    Check(custom.at("NRIndependentFG") == 1u && custom.at("NRFrameGenerationInput") == 5u
              && custom.at("NRPresentFrames") == 1u && custom.at("NRIndependentVFGModel") == 1u,
          "A new Custom Slot keeps saved FG intent, frame handling and the portable VFG preference.");
    for (const auto* key : {"NRIndependentFGBackend", "NRDLSSMFGModel", "NRDLSSMFGMultiplier",
                            "NRDLSSMFGDynamic", "NRIndependentXeFGFrames", "NRIndependentXeFGDynamic"}) {
      Check(!raw.contains(key) && !installed.slots[1].snapshot.contains(key) && !custom.contains(key),
            ("A cold start must not pin the device-specific request: " + std::string(key)).c_str());
    }
    runtime::vk::runtime = saved_runtime;
    const auto restart = [&] {
      profile::loaded = false;
      profile::active = -1;
      profile::state = {};
      runtime::LoadConfiguration();
      Check(profile_sr::profile_mode.load() == profile_sr::GameMode::UNKNOWN,
            "An INI binding alone does not identify the saved profile.");
    };
    const auto read_ahead = [&] {
      Check(profile::StartBoundLoad() && !profile::StartBoundLoad(), "The first device starts one bound read.");
      const auto deadline = GetTickCount64() + 10000;
      for (;;) {
        {
          std::shared_lock lock(profile::worker.mutex);
          if (profile::worker.ready) break;
        }
        if (GetTickCount64() >= deadline) throw std::runtime_error("Bound profile worker did not finish.");
        Sleep(1);
      }
      Check(!profile::loaded && profile::active == -1 && !profile::StartBoundLoad(),
            "The pre-Present read leaves selection to the overlay and survives device recreation.");
    };
    restart();
    Check(runtime::first_install_evidence == Evidence::EXISTING && profile::Snapshot() == installed.last_applied
              && runtime::ReadFgRouteIntent().ImplicitXeSS()
              && renodx::addons::dlss5::fg_route_config::MfgRate(runtime::ReadFgRouteRaw()).implicit_auto,
          "The first restart recovers Balanced from disk while keeping the backend and cadence implicit.");
    const auto boot_ini = Bytes();
    check_sr_answer(profile_sr::GameMode::UNKNOWN, {});
    read_ahead();
    check_sr_answer(profile_sr::GameMode::QUALITY, {2560, 1440});
    check_sr_answer(profile_sr::GameMode::UNKNOWN, {1920, 1080}, NVSDK_NGX_PerfQuality_Value_MaxPerf);
    profile::Initialize();
    Check(profile::loaded && profile::active == 1 && !profile::Busy() && !profile::StartBoundLoad()
              && Bytes() == boot_ini && encoded(disk()) == encoded(installed),
          "The first Present consumes the same verified read without reapplying or rewriting Balanced.");

    Check(WritePrivateProfileStringA(runtime::kConfigSection, "NRDLSSSRGlobalRatio", "7500", ini_path.c_str()) != FALSE,
          "Override the saved ratio outside the game.");
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
    restart();
    read_ahead();
    Check(profile_sr::profile_mode.load() == profile_sr::GameMode::UNKNOWN,
          "An external edit prevents early association even with the same profile ID.");
    check_sr_answer(profile_sr::GameMode::UNKNOWN, {2880, 1620}, -1, NVSDK_NGX_PerfQuality_Value_MaxQuality);
    profile::Initialize();
    Check(profile::loaded && profile::active == -1 && !profile::Busy() && !profile::StartBoundLoad()
              && runtime::ReadPresentRestoreRaw("NRDLSSSRGlobalRatio") == "7500" && encoded(disk()) == encoded(installed),
          "Detached startup keeps the manual ratio and the saved profile intact.");
    load_unbound();
    data::State retained;
    Check(!profile::fresh_storage && !profile::TryInitializeBalanced(runtime::CurrentFirstInstallEvidence(), supported)
              && runtime::kSetUnifiedDlssSr.Get() == 0.f && runtime::kSetIndependentFg.Get() == 0.f
              && !runtime::ReadPresentRestoreRaw("ProfileGameId") && !runtime::ReadPresentRestoreRaw("ProfileBalancedInitialized")
              && data::Read(installed_path, profile::Validate, &retained) && encoded(retained) == encoded(installed),
          "Removing the INI binding leaves this game's prior Slots intact and never starts a new pipeline.");
    if (!SetEnvironmentVariableW(L"LOCALAPPDATA", (root / L"appdata").c_str())) {
      throw std::runtime_error("Cannot restore the profile fixture root.");
    }
    seed();
    write_ini(existing + "NRHookPoint=0\r\n");
    Check(runtime::first_install_evidence == Evidence::EXISTING && runtime::hook_point.load() == runtime::kHookUpscaled
              && renodx::addons::dlss5::sr::profile_mode.load() == renodx::addons::dlss5::sr::GameMode::UNKNOWN
              && runtime::preset.load() == 2u && runtime::nr_resolution_scale.load() == 0.67f
              && !runtime::ReadPresentRestoreRaw("NRUnifiedDLSSSR") && !runtime::ReadPresentRestoreRaw("NRIndependentFG"),
          "An existing INI keeps its explicit location and does not acquire SR or FG requests.");
    write_ini(existing + "NeuralUplift=0\r\nNRSceneFeed=0\r\nNRUnifiedDLSSSR=0\r\nNRDLSSSRPreset=0\r\n"
                         "NRDLSSSRRatioNativeAA=5000\r\nNRIndependentFG=0\r\nNRFrameGenerationInput=0\r\n");
    const auto before_upgrade = Bytes();
    profile::fresh_storage = true;
    Check(runtime::first_install_evidence == Evidence::EXISTING
              && !profile::TryInitializeBalanced(runtime::first_install_evidence, supported)
              && runtime::kSetEnabled.Get() == 0.f && runtime::kSetSceneFeed.Get() == 0.f
              && runtime::kSetUnifiedDlssSr.Get() == 0.f && runtime::kSetDlssSrPreset.Get() == 0.f
              && runtime::kSetIndependentFg.Get() == 0.f && runtime::kSetFgInput.Get() == 0.f
              && runtime::ReadPresentRestoreRaw("NRDLSSSRRatioNativeAA") == "5000" && Bytes() == before_upgrade,
          "Ordinary upgrade preserves explicit off, SDK Auto, the old FG input and dormant per-mode ratios.");
    write_ini(existing + "NRHookPoint=2\r\nNRResolutionScale=1\r\n");
    Check(runtime::first_install_evidence == Evidence::EXISTING && runtime::nr_resolution_scale.load() == 1.f,
          "Vulkan preserves an existing explicitly saved 100% working scale on load.");
    write_ini(existing + "NRPreUpscale=0\r\n");
    Check(runtime::hook_point.load() == runtime::kHookUpscaled, "Explicit legacy false still means Upscaled.");
    write_ini(existing + "NRPreUpscale=1\r\n");
    Check(runtime::hook_point.load() == runtime::kHookRender, "Explicit legacy true still means Render.");
    write_ini(existing + "NRPreUpscale=1\r\nNRHookPoint=0\r\nNRPreset=1\r\nNRResolutionScale=0.5\r\n");
    Check(runtime::hook_point.load() == runtime::kHookUpscaled && runtime::preset.load() == 1u
              && runtime::nr_resolution_scale.load() == 0.5f, "Explicit modern values take precedence.");
    const runtime::Setting* controls[]{&runtime::kSetHookPoint, &runtime::kSetPreset, &runtime::kSetResolutionScale};
    runtime::ResetSettings({controls});
    Check(balanced_picture(), "Local reset restores the registered Balanced NR controls.");
    runtime::LoadConfiguration();
    Check(balanced_picture(), "The NR controls survive configuration reload.");
    write_ini(saved_ini);
    runtime::temporal_vulkan_present_ready = saved_present_ready;
    runtime::stage_source_api = saved_api;
  }
  prepare();
  Check(profile::ApplySnapshot({{"NRResolutionScale", 1.f}}, &error), "Set distinct initial scale for real rollback test.");
  const auto original = profile::Snapshot();
  const auto ini_before = Bytes();
  const auto state_before = encoded(profile::state);
  for (const auto evidence : {Evidence::UNKNOWN, Evidence::EXISTING}) {
    Check(!profile::TryInitializeBalanced(evidence, supported), "Unknown or existing NR configuration never initializes.");
  }
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, {}), "Missing capability callback blocks initialization.");
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, [](const Json&, std::string*) { return false; }),
        "Unsupported capability blocks initialization.");
  Check(Bytes() == ini_before && profile::Snapshot() == original && encoded(profile::state) == state_before,
        "Rejected evidence/capability preserves settings, INI and profile state.");
  profile::fresh_storage = false;
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Existing, relocated or missing old storage cannot initialize.");
  profile::fresh_storage = true;
  for (const auto* key : {"ProfileGameId", "ProfileBalancedInitialized"}) {
    const auto saved_ini = Bytes();
    const auto saved_state = profile::state;
    const auto saved_evidence = runtime::first_install_evidence;
    // Real ReShade returns false for a zero-element value. Presence evidence
    // comes from LoadConfiguration's disk scan, not a fabricated raw getter.
    {
      std::ofstream fixture(ini_path, std::ios::binary | std::ios::trunc);
      fixture << "[OTHER.ADDON]\r\nPersistent=17\r\n[" << runtime::kConfigSection << "]\r\n" << key << "=\r\n";
      if (!fixture) throw std::runtime_error("Cannot seed empty metadata INI.");
    }
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
    runtime::LoadConfiguration();
    Check(!runtime::ReadPresentRestoreRaw(key).has_value(), "Empty metadata follows the real ReShade raw-value contract.");
    Check(runtime::first_install_evidence == Evidence::EXISTING,
          "LoadConfiguration identifies an otherwise empty metadata-only INI as existing.");
    const auto after_load = profile::Snapshot();
    const auto after_load_ini = Bytes();
    Check(!profile::TryInitializeBalanced(runtime::first_install_evidence, supported)
              && !profile::first_install.pending && profile::Snapshot() == after_load
              && Bytes() == after_load_ini && encoded(profile::state) == encoded(saved_state),
          "Actual loaded empty identity/marker evidence blocks initialization without side effects.");
    {
      std::ofstream fixture(ini_path, std::ios::binary | std::ios::trunc);
      fixture << saved_ini;
      if (!fixture) throw std::runtime_error("Cannot restore empty metadata fixture INI.");
    }
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
    runtime::LoadConfiguration();
    Check(profile::ApplySnapshot(original, &error) && profile::Snapshot() == original,
          "Empty metadata case restores original running settings before marker failure injection.");
    profile::state = saved_state;
    runtime::first_install_evidence = saved_evidence;
    profile::observed_snapshot = profile::Snapshot();
    profile::observed_epoch = runtime::profile_commit_epoch.load();
    profile::observed_reload_epoch = runtime::profile_reload_epoch.load();
  }
  profile::state.revision = 1;
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Old manifest, including detached selection, blocks initialization.");
  profile::state.revision = 0;
  profile::state.slots[0].overrides["NRIntensity"] = 0.5f;
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Explicit old override blocks initialization.");
  profile::state.slots[0].overrides.clear();
  profile::state.slots[4] = {.name = "Existing", .populated = true, .template_version = 4,
                             .snapshot = {{"NRIntensity", .25f}, {"NRPresentGuides", 0u}}};
  const auto existing_slots = encoded(profile::state);
  const auto before_custom = Bytes();
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported)
            && encoded(profile::state) == existing_slots && profile::Snapshot() == original && Bytes() == before_custom,
        "A pre-existing sparse custom Slot blocks a new-install recipe and stays byte-for-byte unchanged.");
  profile::state.slots[4] = {};
  profile::writable = false;
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Unavailable or corrupt storage blocks initialization.");
  profile::writable = true;
  failed_key = "ProfileBalancedInitialized";
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Marker write failure prevents any application.");
  Check(profile::Snapshot() == original && !profile::first_install.pending, "Marker failure keeps original configuration.");
  failed_key.clear();

  prepare();
  const auto expected = data::Template(1, profile::defaults_snapshot);
  const auto saved_api = runtime::stage_source_api.exchange(renodx::addons::dlss5::capability::Api::VULKAN);
  const bool saved_present_ready = runtime::temporal_vulkan_present_ready.exchange(true);
  const auto saved_vk_runtime = runtime::vk::runtime;
  // The actual profile Apply path validates the native runtime independently
  // of the synthetic first-install support callback.
  runtime::vk::runtime = {.device = reinterpret_cast<VkDevice>(uintptr_t{0xCA9108})};
  Check(runtime::QueryConfigurationCapability(expected).CanSubmit(),
        "Synthetic Vulkan runtime and Present window can accept the actual Balanced target.");
  Check(profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Proven clean Vulkan first install begins durable preparation.");
  Check(profile::active == -1 && profile::Snapshot() == original, "No association or real apply before storage completion.");
  profile::Request(profile::Action::SWITCH, 0);
  Check(profile::pending_action == profile::Action::NONE, "User action cannot interleave with first-install preparation.");
  settle();
  const auto applied = profile::Snapshot();
  const auto saved = disk();
  Check(profile::active == 1 && profile::state.last_applied == applied
            && saved.selected == "official_balanced" && saved.last_applied == applied,
        "Vulkan first install persists the actual normalized pipeline intent.");
  for (const auto& [key, value] : expected.items()) {
    Check(runtime::preset_ui::ReadSetting(key) == value, ("Vulkan Balanced request: " + key).c_str());
  }
  runtime::vk::runtime = saved_vk_runtime;
  runtime::temporal_vulkan_present_ready = saved_present_ready;
  runtime::stage_source_api = saved_api;
  Check(profile::undo.available && profile::undo.configuration, "First install retains existing transactional Undo.");
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Successful initialization never repeats.");
  profile::Request(profile::Action::UNDO);
  settle();
  Check(profile::Snapshot() == original && profile::active == -1 && profile::state.selected.empty(),
        "Undo restores original running values and detaches Balanced.");
  Check(!profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported)
            && runtime::ReadPresentRestoreRaw("ProfileBalancedInitialized") == "1", "Undo/detach retains persistent no-repeat marker.");

  prepare();
  failed_key = "ProfileGameId";
  Check(profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Identity failure injection starts initialization.");
  settle();
  Check(profile::Snapshot() == original && profile::active == -1 && profile::state.selected.empty()
            && !profile::first_install.pending && profile::save_failed, "Identity persistence failure leaves original settings and association.");
  failed_key.clear();
  settle();

  prepare();
  const auto safe_path = profile::storage_path;
  profile::storage_path = root / "absent-parent" / "slots.json";
  Check(profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Store failure injection starts initialization.");
  settle();
  Check(profile::Snapshot() == original && profile::active == -1 && profile::state.selected.empty()
            && profile::save_failed, "Store failure cannot apply Balanced or select it.");
  profile::storage_path = safe_path;
  settle();

  prepare();
  failed_key = "NRResolutionScale";
  Check(profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Apply readback failure injection starts initialization.");
  settle();
  Check(profile::Snapshot() == original && profile::active == -1 && profile::state.selected.empty()
            && disk().selected.empty(), "Batch Apply rollback keeps original values and clears prepared disk association.");
  failed_key.clear();

  prepare();
  unsigned capability_calls = 0;
  Check(profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, [&](const Json&, std::string*) { return ++capability_calls == 1; }),
        "Capability is initially available.");
  settle();
  Check(capability_calls == 2 && profile::Snapshot() == original && profile::active == -1 && disk().selected.empty(),
        "Capability loss during storage prevents application and clears prepared association.");

  prepare();
  Check(profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Concurrent-edit cancellation starts initialization.");
  runtime::kSetIntensity.Commit(0.8125f);
  const auto edited = profile::Snapshot();
  settle();
  Check(profile::Snapshot() == edited && profile::active == -1 && disk().selected.empty(),
        "Concurrent user edit cancels initialization without overwriting it.");
  Check(profile::ApplySnapshot(original, &error), "Restore initialization fixture.");

  // A saved identity whose file is missing is not evidence of a new install.
  prepare();
  const auto missing_id = profile::game_id;
  Check(WritePrivateProfileStringA(runtime::kConfigSection, "ProfileGameId", missing_id.c_str(), ini_path.c_str()) != FALSE,
        "Seed identity with absent old manifest.");
  profile::loaded = false;
  profile::Initialize();
  settle(false);
  Check(profile::loaded && !profile::fresh_storage && profile::game_id == missing_id
            && !profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Real load of missing old manifest never becomes fresh storage.");

  prepare();
  {
    std::ofstream file(profile::storage_path);
    file << "broken manifest";
  }
  Check(WritePrivateProfileStringA(runtime::kConfigSection, "ProfileGameId", profile::game_id.c_str(), ini_path.c_str()) != FALSE,
        "Seed identity with corrupt manifest.");
  profile::loaded = false;
  profile::Initialize();
  settle(false);
  Check(!profile::loaded && !profile::writable && !profile::fresh_storage
            && profile::Snapshot() == original
            && !profile::TryInitializeBalanced(Evidence::PROVEN_EMPTY, supported), "Real corrupt manifest load keeps configuration and blocks initialization.");
  seed();
}
