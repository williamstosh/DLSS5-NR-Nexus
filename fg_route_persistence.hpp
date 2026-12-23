/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Composed in the configuration owner, alongside ReShade's saved-value observer.

inline bool WriteFgRouteGroup(fg_route_config::Changes changes, uint32_t groups = 0,
                              std::optional<uint64_t> expected_revision = {}) {
  using namespace fg_route_config;
  const auto path = ReShadeBaseDirectory() / L"ReShade.ini";
  const auto disk = ReadDisk(path, kConfigSection);
  for (const auto& [key, value] : changes) groups |= Groups(key);
  groups |= ROUTE;
  std::unique_lock lock(fg_route_state.mutex);
  if (expected_revision && fg_route_state.intent.revision != *expected_revision) return false;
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
  for (const auto& [key, value] : changes) {
    if (backup[key] == value) continue;
    configuration::Set(nullptr, kConfigSection, key.c_str(), value ? value->c_str() : nullptr);
  }
  for (const auto& [key, value] : changes) {
    if (ReadPresentRestoreRaw(key.c_str()) == value) continue;
    bool restored = true;
    for (const auto& [saved_key, old] : backup) {
      const auto actual = ReadPresentRestoreRaw(saved_key.c_str());
      if (actual == old) continue;
      if (actual == changes.at(saved_key)) {
        configuration::Set(nullptr, kConfigSection, saved_key.c_str(), old ? old->c_str() : nullptr);
      }
      restored &= ReadPresentRestoreRaw(saved_key.c_str()) == old;
    }
    if (!restored) {
      fg_route_state.recovery = std::move(backup);
      fg_route_state.writable = false;
    }
    NoteIniIssue(key.c_str(), restored ? "Save failed; previous frame generation settings restored."
                                      : "Save failed; recovery values retained. Reload before saving again.");
    return false;
  }
  for (const auto& key : keys) {
    if (!(key.groups & groups)) continue;
    if (const auto raw = Value(disk->raw, key.name)) fg_route_state.disk[key.name] = *raw;
    else fg_route_state.disk.erase(key.name);
  }
  Overlay(&fg_route_state.raw, changes);
  fg_route_state.intent = Decode(fg_route_state.raw);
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

inline bool SaveFgRouteSelection(fg_route_config::Route route, std::optional<uint32_t> intel_pacing = {}) {
  if (route.backend > 3 || route.model > 2 || (intel_pacing && (route.backend != 1 || !fg_route_config::ValidPacing(*intel_pacing)))) return false;
  fg_route_config::Changes changes{{"NRIndependentFGBackend", std::to_string(route.backend)},
                                  {"NRIndependentXeFGStreamline", std::nullopt}};
  if (route.backend == 3) changes["NRDLSSMFGModel"] = std::to_string(route.model);
  if (intel_pacing) changes["NRIndependentXeFGHighMultiplierPacing"] = std::to_string(*intel_pacing);
  if (route.backend == 2) changes["NRIndependentVFGPreferDriverPacing"] = {};
  if (!WriteFgRouteGroup(std::move(changes))) return false;
  independent_dxgi_backend.store(route.backend, std::memory_order_relaxed);
  if (route.backend == 3) dlss_mfg_model.store(route.model, std::memory_order_relaxed);
  if (intel_pacing) standalone_xefg_high_multiplier_pacing.store(*intel_pacing, std::memory_order_relaxed);
  return true;
}

// The output owner checks window generation, ownership and actual delivery.
// A receipt only schedules work. INI access runs on the existing disk worker.
inline bool ConfirmLegacyFgRoute(uint64_t revision, const fg_route_config::LegacyMfgCandidate& candidate) {
  std::unique_lock lock(fg_route_state.mutex);
  if (!fg_route_state.writable || !CurrentFgRouteRevision(revision) || !fg_route_state.intent.legacy_xefg_streamline) return false;
  auto allowed = fg_route_state.intent.candidate;
  if (allowed.linked_limit_fps == candidate.limit_fps) allowed.limit_fps = candidate.limit_fps;
  if (candidate != allowed) return false;
  fg_route_state.delivery = std::pair{revision, candidate};
  independent_fg_saved.next_disk_check_ns.store(0, std::memory_order_release);
  return true;
}
