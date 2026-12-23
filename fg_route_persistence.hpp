/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Composed in the configuration owner, alongside ReShade's saved-value observer.

inline bool WriteFgRouteGroup(fg_route_config::Changes changes, uint32_t groups = 0,
                              std::optional<uint64_t> expected_revision = {},
                              const fg_route_config::LegacyMfgCandidate* promoted = nullptr,
                              const std::atomic_bool* window_valid = nullptr, bool require_disk = false,
                              const fg_route_config::Raw* expected = nullptr, std::optional<uint64_t> load_epoch = {}) {
  using namespace fg_route_config;
  const auto path = ReShadeBaseDirectory() / L"ReShade.ini";
  static std::shared_mutex transaction_mutex;
  const std::unique_lock transaction_lock(transaction_mutex);
  const auto disk = ReadDisk(path, kConfigSection);
  // Guard an unfinished operation against any participating disk field changing
  // while the edit waits in the worker's queue.
  if (changes.contains(PENDING_EDIT) && (changes.at(PENDING_EDIT) || (expected && expected->contains(PENDING_EDIT))))
    groups |= ROUTE | INTEL | VFG | MFG | SOFTWARE | FSR;
  if (!changes.contains(PENDING_EDIT) && disk && disk->raw.contains(PENDING_EDIT)) {
    auto after = disk->raw;
    Overlay(&after, changes);
    if (SupersededPendingEdit(after, profiles::ExecutableOwner())) changes[PENDING_EDIT] = std::nullopt;
  }
  for (const auto& [key, value] : changes) groups |= Groups(key);
  groups |= ROUTE;
  std::unique_lock lock(fg_route_state.mutex);
  const auto same_load = [&] { return !load_epoch || *load_epoch == fg_route_state.load_epoch.load(std::memory_order_acquire); };
  if (!same_load() || (expected_revision && fg_route_state.intent.revision != *expected_revision)
      || (expected && !SameGroup(fg_route_state.raw, *expected, groups))) return false;
  if (!fg_route_state.writable || !disk || !MayWrite(fg_route_state.disk, fg_route_state.raw, *disk, groups, kConfigVersion)) {
    NoteIniIssue("NRIndependentFGBackend", "Configuration changed or is read-only; reload before saving frame generation.");
    return false;
  }
  const auto cache_version = ReadPresentRestoreRaw("ConfigVersion");
  if (cache_version) {
    Raw version{{"ConfigVersion", *cache_version}};
    if (!Number(version, "ConfigVersion", 0, kConfigVersion)) return false;
  }
  for (const auto& key : keys) {
    if (!(key.groups & groups)) continue;
    const auto cached = ReadPresentRestoreRaw(key.name);
    if (cached != Value(fg_route_state.raw, key.name) && cached != Value(fg_route_state.disk, key.name)) {
      NoteIniIssue(key.name, "Configuration changed; reload before saving frame generation.");
      return false;
    }
  }
  Changes backup;
  for (const auto& [key, value] : changes) backup[key] = ReadPresentRestoreRaw(key.c_str());
  if (window_valid && !window_valid->load(std::memory_order_acquire)) return false;
  for (const auto& [key, value] : changes) {
    if (backup[key] == value) continue;
    configuration::Set(nullptr, kConfigSection, key.c_str(), value ? value->c_str() : nullptr);
  }
  const auto matches = [](const Raw& actual, const Changes& target) {
    for (const auto& [key, value] : target) if (Value(actual, key) != value) return false;
    return true;
  };
  bool disk_verified = !require_disk;
  std::optional<Disk> observed;
  if (require_disk) {
    // The host normally flushes its INI on the next one-second Present cycle.
    // Leave the render thread and its cached request free while awaiting that receipt.
    auto desired = disk->raw;
    Overlay(&desired, changes);
    lock.unlock();
    for (unsigned attempt = 0; attempt != 40; ++attempt) {
      if ((window_valid && !window_valid->load(std::memory_order_acquire))
          || (expected_revision && !CurrentFgRouteRevision(*expected_revision)) || !same_load() || shutting_down.load()) break;
      observed = ReadDisk(path, kConfigSection);
      if (observed) {
        if (!MayWrite(disk->raw, desired, *observed, groups, kConfigVersion)) break;
        disk_verified = matches(observed->raw, changes);
        if (disk_verified) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    lock.lock();
    if (!same_load() || (expected_revision && !CurrentFgRouteRevision(*expected_revision))) disk_verified = false;
  }
  for (const auto& [key, value] : changes) {
    if (disk_verified && ReadPresentRestoreRaw(key.c_str()) == value
        && (!window_valid || window_valid->load(std::memory_order_acquire))) continue;
    if (require_disk) {
      lock.unlock();
      observed = ReadDisk(path, kConfigSection);
      lock.lock();
    }
    bool restored = true;
    const bool may_restore = !require_disk || (observed && observed->writable
        && (!observed->raw.contains("ConfigVersion") || Number(observed->raw, "ConfigVersion", 0, kConfigVersion)));
    for (const auto& [saved_key, old] : backup) {
      const auto actual = ReadPresentRestoreRaw(saved_key.c_str());
      if (!may_restore) {
        restored = false;
        continue;
      }
      // If a different editor supplied a third value during the flush, preserve
      // that disk value in the shared host cache rather than replaying stale data.
      if (observed) {
        const auto external = Value(observed->raw, saved_key);
        if (external != Value(disk->raw, saved_key) && external != changes.at(saved_key)) {
          if (actual == changes.at(saved_key)) {
            configuration::Set(nullptr, kConfigSection, saved_key.c_str(), external ? external->c_str() : nullptr);
          }
          restored = false;
          continue;
        }
      }
      if (actual == old) continue;
      if (actual == changes.at(saved_key)) {
        configuration::Set(nullptr, kConfigSection, saved_key.c_str(), old ? old->c_str() : nullptr);
      }
      restored &= ReadPresentRestoreRaw(saved_key.c_str()) == old;
    }
    if (require_disk && restored) {
      lock.unlock();
      restored = false;
      for (unsigned attempt = 0; attempt != 40; ++attempt) {
        const auto actual = ReadDisk(path, kConfigSection);
        if (!actual || !actual->writable || (actual->raw.contains("ConfigVersion")
            && !Number(actual->raw, "ConfigVersion", 0, kConfigVersion))) break;
        if (matches(actual->raw, backup)) {
          restored = true;
          break;
        }
        if (shutting_down.load()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      lock.lock();
    }
    std::string reason = "Save failed; previous frame generation settings restored.";
    if (!restored) {
      fg_route_state.recovery = std::move(backup);
      fg_route_state.writable = false;
      presets::Json snapshot = presets::Json::object();
      for (const auto& [original_key, original] : fg_route_state.recovery) {
        snapshot[original_key] = (original ? presets::Json(*original) : presets::Json(nullptr));
      }
      const auto name = "ReShade.ini.nr-nexus-fg-" + std::to_string(GetCurrentProcessId()) + "-"
                      + std::to_string(GetTickCount64()) + ".recovery.json";
      const auto handle = CreateFileW((path.parent_path() / name).c_str(), GENERIC_WRITE, 0, nullptr,
                                      CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
      bool backed_up = false;
      if (handle != INVALID_HANDLE_VALUE) {
        const auto text = snapshot.dump(2);
        DWORD size = 0;
        backed_up = text.size() <= MAXDWORD && WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &size, nullptr)
                    && size == text.size() && FlushFileBuffers(handle);
        CloseHandle(handle);
      }
      reason = (backed_up ? "Save failed; previous raw settings are in " + name + ". Reload before saving."
                          : "Save failed; disk backup also failed. Original values remain in memory; keep this session open.");
    }
    NoteIniIssue(key.c_str(), std::move(reason));
    return false;
  }
  for (const auto& key : keys) {
    if (!(key.groups & groups)) continue;
    if (const auto raw = Value(observed ? observed->raw : disk->raw, key.name)) fg_route_state.disk[key.name] = *raw;
    else fg_route_state.disk.erase(key.name);
  }
  Overlay(&fg_route_state.raw, changes);
  fg_route_state.intent = Decode(fg_route_state.raw, fg_route_state.raw.contains(PENDING_EDIT) ? profiles::ExecutableOwner() : std::string_view{});
  if (changes.contains("NRIndependentFGBackend")) independent_dxgi_backend = fg_route_state.intent.route.backend;
  if (changes.contains("NRDLSSMFGModel")) dlss_mfg_model = fg_route_state.intent.route.model;
  if (changes.contains("NRIndependentXeFGHighMultiplierPacing")) {
    const auto pacing = Number(fg_route_state.raw, "NRIndependentXeFGHighMultiplierPacing", 0, 3).value_or(0);
    standalone_xefg_high_multiplier_pacing = (pacing == 2 ? 3 : pacing);
  }
  if (promoted != nullptr) {
    dlss_mfg_multiplier = promoted->multiplier;
    dlss_mfg_dynamic = promoted->dynamic;
    dlss_mfg_dynamic_maximum = promoted->dynamic_maximum;
    dlss_mfg_dynamic_target = promoted->dynamic_target;
    streamline_limiter = promoted->limiter;
    streamline_limit_fps = promoted->limit_fps;
    fg_route_state.promoted_revision.store(*expected_revision, std::memory_order_release);
  }
  fg_route_state.intent.revision = fg_route_state.revision.fetch_add(1, std::memory_order_acq_rel) + 1;
  lock.unlock();
  for (const auto& [key, value] : changes) {
    if (const auto index = IndependentFgConfigurationIndex(key)) {
      const auto parsed = (value ? ParseIndependentFgConfigurationValue(*index, *value) : std::nullopt);
      TrackIndependentFgConfigurationWrite(*index, parsed, true);
    } else if (const auto parameter = IndependentTemporalParameterIndex(key)) {
      const auto parsed = (value ? ParseIndependentTemporalParameterValue(*parameter, *value) : std::nullopt);
      TrackIndependentTemporalParameterWrite(*parameter, parsed, true);
    }
  }
  return true;
}

inline fg_route_config::Changes FgRouteSelectionChanges(fg_route_config::Route route, std::optional<uint32_t> intel_pacing) {
  fg_route_config::Changes changes{{"NRIndependentFGBackend", std::to_string(route.backend)},
                                  {"NRIndependentXeFGStreamline", std::nullopt}};
  if (route.backend == 3) changes["NRDLSSMFGModel"] = std::to_string(route.model);
  if (intel_pacing) changes["NRIndependentXeFGHighMultiplierPacing"] = std::to_string(*intel_pacing);
  if (route.backend == 2) changes["NRIndependentVFGPreferDriverPacing"] = {};
  changes[fg_route_config::PENDING_EDIT] = std::nullopt;
  return changes;
}

// Persist only the demand the recommendation actually used, not the other
// route's dormant rate or the last fixed rate when Dynamic is active.
inline void CarryFgRouteDemand(fg_route_config::Changes& changes, const fg_route_config::Raw& raw,
                              fg_route_config::Route source, fg_route_config::Route target,
                              fg_route_recommendation::Algorithm algorithm) {
  using fg_route_recommendation::Algorithm;
  if (algorithm != Algorithm::XESS && algorithm != Algorithm::VFG) return;
  const auto [demand, independent] = fg_route_demand::Read(raw, source, algorithm);
  if (independent == (target.backend != 3)) return;
  const bool xe = algorithm == Algorithm::XESS;
  const auto* local_auto = xe ? "NRIndependentXeFGDynamic" : "NRIndependentVFGDynamic";
  const bool explicit_mode = raw.contains(independent ? local_auto : "NRDLSSMFGDynamic");
  if (demand.multiplier || explicit_mode)
    changes[target.backend == 3 ? "NRDLSSMFGDynamic" : local_auto] = demand.dynamic ? "1" : "0";
  if (!demand.multiplier) return;
  const auto* key = target.backend == 3 ? (demand.dynamic ? "NRDLSSMFGDynamicMaximum" : "NRDLSSMFGMultiplier")
      : xe ? (demand.dynamic ? "NRIndependentXeFGDynamicMaxMultiplier" : "NRIndependentXeFGFrames")
           : (demand.dynamic ? "NRIndependentVFGDynamicMaxMultiplier" : "NRIndependentVFGMultiplier");
  changes[key] = std::to_string(demand.multiplier - (target.backend == 1 && !demand.dynamic ? 1u : 0u));
}

inline bool RememberPendingFgAlgorithm(uint32_t algorithm) {
  auto raw = ReadFgRouteRaw();
  auto stamp = fg_route_config::PendingEdit(raw, algorithm, profiles::ExecutableOwner());
  if (stamp.empty()) {
    NoteIniIssue(fg_route_config::PENDING_EDIT, "Cannot save the unfinished output selection.");
    return false;
  }
  return QueueFgEdit({{fg_route_config::PENDING_EDIT, std::move(stamp)}}, {}, std::move(raw));
}

inline bool CompletePendingFgRoute(uint64_t revision, fg_route_recommendation::Algorithm algorithm,
                                   fg_route_recommendation::Method method) {
  namespace rec = fg_route_recommendation;
  if (!rec::Offers(algorithm, method)) return false;
  fg_route_config::Raw raw;
  fg_route_config::Route route;
  {
    const std::shared_lock lock(fg_route_state.mutex);
    const auto& intent = fg_route_state.intent;
    if (intent.revision != revision || intent.pending_algorithm != static_cast<uint32_t>(algorithm)) return false;
    route = intent.route;
    raw = fg_route_state.raw;
  }
  const auto source = route;
  std::optional<uint32_t> pacing;
  if (method == rec::Method::STREAMLINE) route = {3, algorithm == rec::Algorithm::VFG ? 2u : 1u};
  else if (algorithm == rec::Algorithm::VFG) route.backend = 2;
  else { route.backend = 1; pacing = method == rec::Method::NEXUS ? 3u : 0u; }
  auto changes = FgRouteSelectionChanges(route, pacing);
  CarryFgRouteDemand(changes, raw, source, route, algorithm);
  return QueueFgEdit(std::move(changes), {}, std::move(raw), {}, revision);
}

inline bool SaveFgRouteSelection(fg_route_config::Route route, std::optional<uint32_t> intel_pacing = {},
                                 std::optional<fg_route_recommendation::Algorithm> recommended = {}) {
  if (route.backend > 3 || route.model > 2 || (intel_pacing && (route.backend != 1 || !fg_route_config::ValidPacing(*intel_pacing)))) return false;
  auto changes = FgRouteSelectionChanges(route, intel_pacing);
  if (recommended) {
    auto raw = ReadFgRouteRaw();
    CarryFgRouteDemand(changes, raw, fg_route_config::Decode(raw).route, route, *recommended);
    if (fg_render_callback) return QueueFgEdit(std::move(changes), {}, std::move(raw));
    return WriteFgRouteGroup(std::move(changes), 0, {}, nullptr, nullptr, false, &raw);
  }
  if (fg_render_callback) {
    QueueFgEdit(std::move(changes));
    return true;
  }
  if (!WriteFgRouteGroup(std::move(changes))) return false;
  return true;
}
