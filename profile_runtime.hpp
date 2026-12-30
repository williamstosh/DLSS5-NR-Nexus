/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Composed inside dlssnr.hpp, after preset_ui's verified batch application.
namespace profile_ui {
using Json = presets::Json;
namespace data = profiles;

inline bool Managed(std::string_view key) {
  const auto* rule = presets::FindRule(key);
  return rule != nullptr && profiles::ManagedField(*rule);
}

inline bool Validate(std::string_view key, const Json& value) {
  const auto* rule = presets::FindRule(key);
  return rule != nullptr && (profiles::ManagedField(*rule) || data::SlotMetadata(key))
      && preset_ui::ValidateValue(*rule, value);
}

inline bool ValidateStored(std::string_view key, const Json& value) {
  // Accept the pre-migration schema only on read and during checks of the
  // revision being replaced. Outgoing snapshots use the live allowlist.
  return key == kSetAmdFlowRefinement.key || Validate(key, value)
      || look::ValidateRetiredAccumulationKey(key, value);
}

inline Json SnapshotLocked() {
  Json result = Json::object();
  for (const auto& rule : presets::FieldRules()) {
    if (!Managed(rule.key) || preset_ui::FindSetting(rule.key) == nullptr) continue;
    result[rule.key] = preset_ui::ReadSetting(rule.key);
  }
  return result;
}

inline Json Snapshot(bool defaults = false) {
  RuntimeLock lock(runtime_mutex);
  return defaults ? preset_ui::RegisteredProfileDefaults() : SnapshotLocked();
}

// Temporary backend and cadence defaults must not become manual requests
// when saving a Custom Slot. Keep Snapshot() dense for live comparisons.
inline Json CaptureCurrentSlot() {
  RuntimeLock lock(runtime_mutex);
  auto result = SnapshotLocked();
  const auto fg = ReadFgRouteRaw();
  for (const auto* setting : {&kSetIndependentDxgiBackend, &kSetDlssMfgModel, &kSetDlssMfgMultiplier,
                              &kSetDlssMfgDynamic, &kSetXeFGInterpolations, &kSetIndependentXeFGDynamic}) {
    if (!fg.contains(setting->key)) result.erase(setting->key);
  }
  return result;
}

enum class Action { NONE, SWITCH, RESTORE, UNDO };
struct UndoState {
  data::State before;
  data::State after;
  Json running_before = Json::object();
  Json running_after = Json::object();
  std::vector<preset_ui::Difference> edits;
  int previous_active = -1;
  bool available = false;
  bool configuration = false;
  const char* action_label = "Pipeline profiles";
  int action_index = -1;
};
inline data::State state;
inline Json defaults_snapshot = Json::object();
inline Json observed_snapshot = Json::object();

inline Json OfficialTemplate(std::size_t index) {
  return data::Template(index, defaults_snapshot);
}

inline Json ResolveSlot(std::size_t index, const data::Slot& slot, const data::OfficialContext& context = {}) {
  return data::Resolve(index, slot, defaults_snapshot, Validate, context);
}
inline UndoState undo;
inline int active = -1;
inline bool applying = false;
inline data::OfficialContext pending_context;
inline bool loaded = false;
inline bool dirty = false;
inline bool writable = true;
inline bool save_failed = false;
inline std::string game_id;
inline std::filesystem::path storage_path;
inline std::string notice;
inline std::string reset_notice;
inline std::string reset_error;
inline uint64_t serial = 0;
inline uint64_t observed_epoch = 0;
inline uint64_t observed_reload_epoch = 0;
inline Action pending_action = Action::NONE;
inline int pending_index = -1;
inline std::function<void(bool)> pending_completion;
inline int edit_index = 3;
inline int copy_official = 0;
inline char rename[129] = {};
inline bool confirm_replace = false;
inline std::optional<presets::Document> share_request;
enum class SlotTask { NONE, RENAME, COPY, IMPORT, EXPORT, CLEAR, RESTORE };
inline SlotTask slot_task = SlotTask::NONE;
inline int task_index = -1;
struct SlotAnchor {
  ImVec2 minimum;
  ImVec2 maximum;
  ImVec2 menu_minimum;
  ImVec2 menu_maximum;
  bool valid = false;
};
inline SlotAnchor slot_anchor;
struct SlotMenuBounds {
  ImVec2 position;
  ImVec2 size;
};
// Supplied by the overlay before entering its scrolling children.
inline SlotMenuBounds slot_menu_bounds;

inline ImVec2 SlotWindowPosition(const SlotAnchor& anchor, ImVec2 size) {
  // The pinned ReShade ImGui table exposes one overlay surface, not viewport getters.
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const ImVec2 minimum(0.f, 0.f);
  const auto maximum = ImGui::GetIO().DisplaySize;
  ImVec2 position(anchor.minimum.x, anchor.maximum.y + gap);
  if (position.y + size.y > maximum.y) {
    if (anchor.minimum.y - gap - size.y >= minimum.y) {
      position.y = anchor.minimum.y - gap - size.y;
    } else if (anchor.minimum.x - gap - size.x >= minimum.x) {
      position = ImVec2(anchor.minimum.x - gap - size.x, anchor.minimum.y);
    }
  }
  position.x = std::clamp(position.x, minimum.x, (std::max)(minimum.x, maximum.x - size.x));
  position.y = std::clamp(position.y, minimum.y, (std::max)(minimum.y, maximum.y - size.y));
  return position;
}

enum class ResetPhase { NONE, FLUSH, STORE, ROLLBACK };
struct ResetTransaction {
  ResetPhase phase = ResetPhase::NONE;
  int target = -1;
  data::State before;
  data::State detached;
  UndoState previous_undo;
  int previous_active = -1;
  presets::Document document;
  Json configuration = Json::object();
  uint64_t reload_epoch = 0;
  uint64_t commit_epoch = 0;
  std::string error;
  bool recovery_failed = false;
  bool restore_official = false;
  bool clear_custom = false;
  bool submitted = false;
};
inline ResetTransaction reset;

struct FirstInstallTransaction {
  bool pending = false;
  bool submitted = false;
  data::State before;
  Json configuration = Json::object();
  Json target = Json::object();
  uint64_t commit_epoch = 0;
  uint64_t reload_epoch = 0;
  std::function<bool(const Json&, std::string*)> supported;
};
inline FirstInstallTransaction first_install;
inline bool fresh_storage = false;

// Host callbacks run on the profile/UI thread, without the storage mutex.
// Validate the complete proposed configuration; an empty callback preserves the
// existing field/preview validation. The host owns import/dialog exclusion.
inline std::function<bool(const Json&, std::string*)> capability_validator;
inline std::function<bool()> interaction_busy;

inline bool Resetting() {
  return reset.phase != ResetPhase::NONE;
}

// Read through the host cache, never the filesystem on the overlay thread.
// Include excluded diagnostics and raw key presence to detect external edits.
inline Json ResetConfiguration() {
  RuntimeLock lock(runtime_mutex);
  Json result = Json::object();
  for (const auto& rule : presets::FieldRules()) {
    const auto raw = ReadPresentRestoreRaw(rule.key);
    result[rule.key] = {{"value", preset_ui::ReadSetting(rule.key)},
                        {"raw", (raw ? Json(*raw) : Json(nullptr))}};
  }
  for (const auto* key : {"ProfileGameId", "ProfileBalancedInitialized", "ConfigVersion", "NRPresentRestoreScopeConfigVersion",
                          "NRPresentSdrRestoreConfigVersion", "NRPresentHdrPedestalConfigVersion"}) {
    const auto raw = ReadPresentRestoreRaw(key);
    result[key] = (raw ? Json(*raw) : Json(nullptr));
  }
  return result;
}

inline bool ResetWritable() {
  std::shared_lock config_lock(present_restore_configuration.mutex);
  std::shared_lock policy_lock(hdr_pedestal_policy_state.mutex);
  return loaded && writable && present_restore_configuration.global_writable
         && present_restore_configuration.scope.writable
         && present_sdr_restore_config_writable.load()
         && hdr_pedestal_policy_state.configuration.writable;
}

inline void OpenSlotTask(SlotTask task, int index) {
  if (Resetting() || reset.recovery_failed) return;
  if (index < 0 || index >= 6)
    return;
  slot_task = task;
  task_index = index;
}

struct Worker {
  std::shared_mutex mutex;
  bool busy = false;
  bool ready = false;
  bool loading = false;
  bool urgent = false;
  uint64_t serial = 0;
  uint64_t saved_serial = 0;
  ULONGLONG due = 0;
  presets::internal::Handle wake;
  data::State pending;
  data::State result;
  std::filesystem::path path;
  std::string id;
  std::string startup_id;
  std::string error;
  bool relocated = false;
  bool fresh = false;
};
inline Worker worker;

inline int AssociatedSlot(const data::State& saved, const Json& current) {
  if (saved.last_applied == current) {
    for (int i = 0; i < 6; ++i) {
      if (saved.selected == data::SLOT_IDS[i] && saved.slots[i].populated) return i;
    }
  }
  return -1;
}

inline bool OfficialPipeline(const data::State& saved, int index) {
  return index >= 0 && index < 3 && saved.slots[index].template_version >= data::kFirstPipelineTemplateVersion;
}

inline void PublishSrRecommendation(int index) {
  const auto mode = index >= 0 && index < 3 && !bridge::IsCarrierProcess()
      ? sr::RequestedMode(data::RECOMMENDED_SR_MODES[index]) : sr::GameMode::UNKNOWN;
  if (sr::profile_mode.load(std::memory_order_relaxed) != mode) sr::profile_mode.store(mode, std::memory_order_release);
}

// One bounded worker exists only during load or pending edits. It owns a module
// reference and flushes the latest committed snapshot even after the overlay closes.
inline DWORD WINAPI WorkerMain(LPVOID module) {
  {
    bool loading;
    std::string id;
    {
      std::shared_lock lock(worker.mutex);
      loading = worker.loading;
      id = worker.id;
    }
    std::string error;
    if (loading) {
      const auto& owner = data::ExecutableOwner();
      if (owner.empty()) error = "Could not identify this game. Profiles were not loaded.";
      const auto new_id = [&]() {
        unsigned char bytes[16] = {};
        if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return std::string{};
        constexpr char HEX[] = "0123456789abcdef";
        std::string value;
        for (const auto byte : bytes) {
          value += HEX[byte >> 4];
          value += HEX[byte & 15];
        }
        return value;
      };
      const bool new_identity = id.empty();
      bool fresh = false;
      data::State result = data::EmptyState(owner);
      std::filesystem::path path;
      bool relocated = false;
      if (error.empty()) {
        if (id.empty()) id = new_id();
        if (id.empty()) {
          error = "Could not create a game profile identity.";
        } else if (data::StoragePath(id, &path, &error)) {
          const DWORD attributes = GetFileAttributesW(path.c_str());
          if (attributes != INVALID_FILE_ATTRIBUTES) {
            if (data::Read(path, ValidateStored, &result, &error) && result.owner != owner) {
              // A copied INI or moved installation forks its slot data. It must
              // never start writing another game's existing profile document.
              relocated = true;
              id = new_id();
              result.owner = owner;
              result.revision = 0;
              if (id.empty()) error = "Could not create a game profile identity.";
              else data::StoragePath(id, &path, &error);
            }
          } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
            error = "Could not read game profiles. Current settings were kept.";
          } else {
            fresh = new_identity;
            if (fresh) {
              // An absent INI binding cannot prove first use when this game's
              // older Slot file survives. Inspect only the bounded profile root
              // on the storage worker; unknown/unreadable data is not freshness.
              std::error_code scan_error;
              std::filesystem::directory_iterator entries(path.parent_path().parent_path(), scan_error);
              uint32_t inspected = 0;
              if (scan_error) {
                fresh = false;
              }
              const std::filesystem::directory_iterator end;
              for (; entries != end && !scan_error; entries.increment(scan_error)) {
                const auto& entry = *entries;
                if (++inspected > presets::MAX_LIBRARY_ENTRIES) {
                  fresh = false;
                  break;
                }
                if (entry.path() == path.parent_path()) continue;
                const DWORD flags = GetFileAttributesW(entry.path().c_str());
                if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                  fresh = false;
                  break;
                }
                if ((flags & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
                // StoragePath creates a directory before the first save. No file
                // is expected if the game exited without creating any profiles.
                const auto manifest = entry.path() / L"slots.json";
                if (GetFileAttributesW(manifest.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) continue;
                data::State existing;
                std::string read_error;
                if (!data::Read(manifest, ValidateStored, &existing, &read_error) || existing.owner == owner) {
                  fresh = false;
                  break;
                }
              }
              if (scan_error) {
                fresh = false;
              }
            }
          }
        }
      }
      // A game can query NGX before its first Present. Publish only a
      // verified recommendation, leaving all Slot/UI state to Tick.
      if (!new_identity && !relocated && error.empty() && !result.selected.empty() && sr::enabled.load()) {
        data::RemoveSlotMetadata(result.last_applied);
        RuntimeTryLock lock(runtime_mutex);
        if (lock.owns_lock() && !shutting_down.load()) {
          const int index = AssociatedSlot(result, SnapshotLocked());
          if (OfficialPipeline(result, index)) PublishSrRecommendation(index);
        }
      }
      std::unique_lock lock(worker.mutex);
      worker.result = std::move(result);
      worker.id = std::move(id);
      worker.path = std::move(path);
      worker.relocated = relocated;
      worker.fresh = fresh && error.empty();
      worker.error = std::move(error);
      worker.ready = true;
      worker.busy = false;
    } else {
      for (;;) {
        ULONGLONG due;
        bool urgent;
        {
          std::shared_lock lock(worker.mutex);
          due = worker.due;
          urgent = worker.urgent;
        }
        const ULONGLONG now = GetTickCount64();
        if (!urgent && due > now) {
          WaitForSingleObject(worker.wake.value, static_cast<DWORD>((std::min)(due - now, 500ull)));
          continue;
        }
        data::State saving;
        std::filesystem::path path;
        uint64_t saving_serial;
        {
          std::shared_lock lock(worker.mutex);
          saving = worker.pending;
          path = worker.path;
          saving_serial = worker.serial;
        }
        const bool saved = data::Write(path, &saving, saving.revision, Validate, &error, ValidateStored);
        std::unique_lock lock(worker.mutex);
        if (saved) {
          worker.pending.revision = saving.revision;
          worker.result = saving;
          worker.saved_serial = saving_serial;
          if (saving_serial != worker.serial) continue;
        }
        worker.error = std::move(error);
        worker.ready = true;
        worker.busy = false;
        break;
      }
    }
  }
  FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
}

inline bool Busy() {
  if (applying) return true;
  std::shared_lock lock(worker.mutex);
  return worker.busy || worker.ready;
}

inline void Schedule(bool urgent = false) {
  if (reset.recovery_failed) return;
  if (!loaded || !dirty) return;
  if (!writable && reset.phase != ResetPhase::ROLLBACK) return;
  {
    std::shared_lock lock(worker.mutex);
    if (worker.ready || worker.loading || (Resetting() && reset.phase != ResetPhase::FLUSH && worker.busy)) return;
  }
  if (reset.phase != ResetPhase::ROLLBACK) {
    std::shared_lock lock(present_restore_configuration.mutex);
    if (!present_restore_configuration.global_writable) {
      notice = "Newer or invalid game configuration is read-only.";
      save_failed = true;
      return;
    }
  }
  // Persist the private identity only on an explicit profile edit/selection.
  if (reset.phase != ResetPhase::ROLLBACK) {
    configuration::Set(nullptr, kConfigSection, "ProfileGameId", game_id.c_str());
    if (ReadPresentRestoreRaw("ProfileGameId") != game_id) {
      notice = "Could not save the game profile identity. Changes remain unsaved.";
      save_failed = true;
      return;
    }
  }
  std::unique_lock lock(worker.mutex);
  if (worker.ready || worker.loading) return;
  const uint64_t revision = (worker.busy ? worker.pending.revision : state.revision);
  worker.pending = state;
  worker.pending.revision = revision;
  worker.serial = serial;
  worker.due = GetTickCount64() + (urgent ? 0 : 500);
  worker.urgent = urgent;
  worker.path = storage_path;
  if (worker.busy) {
    SetEvent(worker.wake.value);
    return;
  }
  if (worker.wake.value == INVALID_HANDLE_VALUE || worker.wake.value == nullptr) worker.wake = presets::internal::Handle(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  HMODULE module = nullptr;
  if (worker.wake.value == nullptr || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
          reinterpret_cast<LPCWSTR>(WorkerMain), &module)) {
    notice = "Could not start profile storage. Changes remain unsaved.";
    save_failed = true;
    return;
  }
  worker.busy = true;
  save_failed = false;
  worker.error.clear();
  if (HANDLE thread = CreateThread(nullptr, 0, WorkerMain, module, 0, nullptr)) {
    CloseHandle(thread);
  } else {
    worker.busy = false;
    FreeLibrary(module);
    notice = "Could not start profile storage. Changes remain unsaved.";
    save_failed = true;
  }
}

inline bool LitePlacement(int index, const data::Slot& slot) {
  return index == 0 && !slot.overrides.contains("NRHookPoint") && !slot.overrides.contains("NRPasses")
      && !slot.overrides.contains("NRFollowInputRes") && !slot.overrides.contains("NRResolutionScale");
}

inline void PublishPlacement() {
  if (loaded && !first_install.pending) {
    // Keep the initial recommendation while fresh storage and device
    // capability discovery are still converging on the same request.
    const bool startup = fresh_storage && first_install_startup && !first_install_startup->deferred
        && CurrentFirstInstallEvidence() == FirstInstallEvidence::PROVEN_EMPTY;
    const bool official = OfficialPipeline(state, active);
    PublishSrRecommendation(official ? active : startup && active < 0 ? 1 : -1);
  }
  const auto& slot = state.slots[0];
  const bool automatic = slot.template_version >= data::kFirstPipelineTemplateVersion && LitePlacement(active, slot);
  if (automatic != LiteAutomaticRequested()) lite_automatic_requested.store(automatic, std::memory_order_release);
}

inline void Changed(bool urgent = false) {
  PublishPlacement();
  dirty = true;
  ++serial;
  Schedule(urgent);
}

inline void Observe() {
  if (applying || Resetting() || reset.recovery_failed || first_install.pending) return;
  const auto reloaded = profile_reload_epoch.load(std::memory_order_relaxed);
  if (loaded && reloaded != observed_reload_epoch) {
    observed_reload_epoch = reloaded;
    const auto current = Snapshot();
    if (active >= 0 && current != observed_snapshot) {
      active = -1;
      state.selected.clear();
      observed_snapshot = current;
      observed_epoch = profile_commit_epoch.load();
      notice = "Game settings changed elsewhere. The last selected profile was not reapplied.";
      Changed();
      return;
    }
  }
  const auto epoch = profile_commit_epoch.load(std::memory_order_relaxed);
  static uint64_t observed_fg_revision = 0;
  const auto revision = fg_route_state.revision.load(std::memory_order_acquire);
  if (!loaded || (epoch == observed_epoch && observed_fg_revision == revision)) return;
  const bool pending_fg = FgConfigurationPending();
  if (pending_fg && epoch == observed_epoch) return;
  Json current = Snapshot();
  if (pending_fg) {
    // The FG group is not committed yet. Preserve its last receipt while
    // recording independent edits before the player can switch Slots.
    for (auto& [key, value] : current.items()) {
      if (!fg_route_config::Groups(key)) continue;
      if (const auto it = observed_snapshot.find(key); it != observed_snapshot.end()) value = *it;
    }
  } else {
    observed_fg_revision = revision;
  }
  observed_epoch = epoch;
  if (active < 0) {
    observed_snapshot = current;
    return;
  }
  if (current == observed_snapshot) return;
  auto& slot = state.slots[active];
  const bool official = active < 3;
  const auto base = official ? OfficialTemplate(active) : Json::object();
  for (const auto& [key, value] : current.items()) {
    if (observed_snapshot.contains(key) && observed_snapshot[key] == value) continue;
    // An edit to one field must not claim the other fields of a sparse Slot.
    slot.snapshot[key] = value;
    if (!official) continue;
    if (base.contains(key) && base[key] == value) slot.overrides.erase(key);
    else slot.overrides[key] = value;
  }
  state.last_applied = current;
  observed_snapshot = current;
  Changed();
}

inline bool ValidateSnapshotFields(const Json& settings, std::string* error) {
  if (!settings.is_object()) {
    *error = "Profile contains unsupported settings. Current settings were kept.";
    return false;
  }
  for (const auto& [key, value] : settings.items()) {
    if (!Validate(key, value) || (!data::SlotMetadata(key) && preset_ui::FindSetting(key) == nullptr)) {
      *error = "Profile contains unsupported settings. Current settings were kept.";
      return false;
    }
  }
  return true;
}

inline bool ValidateSnapshotCapability(const Json& settings, std::string* error, bool lite = false) {
  if (settings.value("NRHookPoint", UINT32_MAX) == kHookPresent
      && ((CurrentExecutionApi() == capability::Api::VULKAN && !temporal_vulkan_present_ready.load())
          || (D3D11OnlySession() && !Dx11NativeRoute()) || present_unusable.load())) {
    *error = "Profile contains unsupported settings. Current settings were kept.";
    return false;
  }
  if (capability_validator) {
    // A resolved profile is a complete managed target. Validate it as an
    // independent candidate so a stale current Stage or pass count cannot
    // reject a direct atomic switch. Partial callers retain the current
    // values for the field-level validation API.
    bool complete = true;
    for (const auto& rule : presets::FieldRules()) {
      if (Managed(rule.key) && !settings.contains(rule.key)) {
        complete = false;
        break;
      }
    }
    auto proposed = (complete ? settings : Snapshot());
    if (!complete) proposed.update(settings);
    data::RemoveSlotMetadata(proposed);
    try {
      if (!capability_validator(proposed, error)) {
        if (lite && proposed.value("NRHookPoint", UINT32_MAX) == kHookRender && proposed.value("NRPasses", 0u) == 1
            && ValidateSnapshotCapability(LitePresentSettings(proposed), error)) {
          error->clear();
          return true;
        }
        if (error->empty()) {
          *error = "Profile contains unsupported settings. Current settings were kept.";
        }
        return false;
      }
    } catch (const std::exception& exception) {
      *error = exception.what();
      return false;
    }
  }
  return true;
}

inline bool ValidateSnapshot(const Json& settings, std::string* error) {
  return ValidateSnapshotFields(settings, error) && ValidateSnapshotCapability(settings, error);
}

inline bool ApplySnapshot(const Json& settings, std::string* error,
                          const std::shared_ptr<preset_ui::BatchResult>& batch = {}) {
  if (!ValidateSnapshotFields(settings, error) || !ValidateSnapshotCapability(settings, error, batch && batch->lite_placement)) {
    return false;
  }
  auto document = presets::SlotDocument(Json::object(), settings);
  data::RemoveSlotMetadata(document.settings);
  return document.settings.empty()
      || preset_ui::Apply(document, true, false, error, false, nullptr, false, nullptr, nullptr, nullptr, {}, batch);
}

// The FG writer acknowledges the whole group on a later menu/Present callback.
// The current Slot owns no changes until both the group and the other fields commit.
template <typename Start>
inline void Submit(Start start, preset_ui::BatchResult::Completion complete) {
  auto batch = std::make_shared<preset_ui::BatchResult>();
  batch->complete = [complete = std::move(complete)](bool ok, const std::string& error,
                                                     std::vector<preset_ui::Difference> edits) {
    applying = false;
    complete(ok, error, std::move(edits));
  };
  std::string error;
  applying = true;
  const bool ok = start(batch, &error);
  if (!batch->deferred) batch->Finish(ok, error);
  else notice = "Waiting for configuration save";
}

inline void FinishUndo() {
  undo.available = false;
  observed_epoch = profile_commit_epoch.load();
  Changed(true);
  notice = "Profile action undone. Later edits were kept.";
}

inline void ExecuteAction(bool persist = true) {
  const auto action = pending_action;
  const int index = pending_index;
  const auto context = std::exchange(pending_context, data::OfficialContext{});
  auto completion = std::exchange(pending_completion, {});
  pending_action = Action::NONE;
  pending_index = -1;
  const auto before = state;
  const int previous_active = active;
  Json running_before = Snapshot();
  Json target;
  std::string error;
  if (action == Action::UNDO) {
    if (!undo.available) return;
    if (undo.configuration) {
      const bool unchanged = running_before == undo.running_after;
      Submit([](const auto& batch, auto* message) {
        return preset_ui::Undo(message, &undo.edits, batch);
      }, [unchanged](bool ok, const std::string& message, auto) {
        if (!ok) {
          notice = message;
          return;
        }
        const auto restored = Snapshot();
        active = unchanged && restored == undo.running_before ? undo.previous_active : -1;
        state.selected = active >= 0 ? std::string(data::SLOT_IDS[active]) : "";
        state.last_applied = restored;
        observed_snapshot = restored;
        if (active >= 0) state.slots[active] = undo.before.slots[active];
        FinishUndo();
      });
      return;
    } else {
      for (size_t i = 0; i < state.slots.size(); ++i) {
        const auto& saved = undo.after.slots[i];
        const auto& now = state.slots[i];
        if (now.name != saved.name || now.snapshot != saved.snapshot || now.overrides != saved.overrides
            || now.populated != saved.populated) {
          notice = "Profiles changed after this action. Undo was not applied.";
          return;
        }
      }
      const auto revision = state.revision;
      state = undo.before;
      state.revision = revision;
      active = (Snapshot() == state.last_applied ? undo.previous_active : -1);
    }
    FinishUndo();
    return;
  }
  if (index < 0 || index >= 6 || !state.slots[index].populated) {
    notice = "Empty slot. Save current settings or copy an official profile to create it.";
    if (completion) completion(false);
    return;
  }
  auto slot = state.slots[index];
  if (index < 3) slot.overrides = data::OfficialOverrides(slot);
  if (action == Action::RESTORE) {
    data::ResetPictureOverrides(slot);
  }
  try {
    target = ResolveSlot(index, slot, context);
  } catch (const std::exception& exception) {
    notice = exception.what();
    if (completion) completion(false);
    return;
  }
  // Managing an inactive official slot must not select or apply it.
  if (action == Action::RESTORE && active != index) {
    state.slots[index].overrides = slot.overrides;
    data::UpdatePicture(state.slots[index], std::move(target));
    state.slots[index].template_version = data::TEMPLATE_VERSION;
    undo = {.before = before, .after = state, .previous_active = previous_active, .available = true,
            .action_label = "Restore official defaults", .action_index = index};
    Changed(true);
    notice = "Official defaults restored.";
    return;
  }
  Submit([&](const auto& batch, auto* message) {
    batch->lite_placement = LitePlacement(index, slot);
    return ApplySnapshot(target, message, batch);
  }, [action, index, slot, target, before, running_before, previous_active, persist, completion = std::move(completion)](
          bool ok, const std::string& message, std::vector<preset_ui::Difference> edits) {
    if (!ok) {
      notice = message;
      if (completion) completion(false);
      return;
    }
    active = index;
    state.selected = std::string(data::SLOT_IDS[index]);
    state.last_applied = Snapshot();
    if (index < 3) data::UpdatePicture(state.slots[index], target);
    state.slots[index].overrides = slot.overrides;
    state.slots[index].template_version = data::TEMPLATE_VERSION;
    observed_snapshot = state.last_applied;
    observed_epoch = profile_commit_epoch.load();
    undo = {.before = before, .after = state, .running_before = running_before,
            .running_after = state.last_applied, .edits = std::move(edits), .previous_active = previous_active,
            .available = true, .configuration = true,
            .action_label = (action == Action::RESTORE ? "Restore official defaults" : "Apply"),
            .action_index = index};
    if (persist) Changed(true);
    notice = action == Action::RESTORE ? "Official defaults restored."
                                       : "Profile applied. Runtime execution is pending confirmation.";
    if (completion) completion(true);
  });
}

// Host entry point: invoke only after runtime capability discovery. The callback
// must verify the requested Stage/resolution/model contract, without applying it.
// Persist the proposed association first, so IO failures cannot change settings.
inline bool TryInitializeBalanced(FirstInstallEvidence evidence,
                                 const std::function<bool(const Json&, std::string*)>& supported) {
  if (evidence != FirstInstallEvidence::PROVEN_EMPTY || !supported || !fresh_storage || slider_pending
      || !loaded || !ResetWritable() || dirty || Busy() || save_failed || active >= 0
      || Resetting() || reset.recovery_failed || first_install.pending
      || slot_task != SlotTask::NONE || (interaction_busy && interaction_busy())
      || pending_action != Action::NONE || state.revision != 0 || !state.selected.empty()
      || !state.last_applied.empty() || ReadPresentRestoreRaw("ProfileGameId").has_value()
      || ReadPresentRestoreRaw("ProfileBalancedInitialized").has_value()) return false;
  for (std::size_t index = 0; index < state.slots.size(); ++index) {
    const auto& slot = state.slots[index];
    if (!slot.overrides.empty() || !slot.snapshot.empty() || (index >= 3 && slot.populated)) return false;
  }
  Json target;
  std::string error;
  try {
    target = ResolveSlot(1, state.slots[1]);
    if (!ValidateSnapshot(target, &error) || !supported(target, &error)) return false;
  } catch (const std::exception& exception) {
    notice = exception.what();
    return false;
  }
  configuration::Set(nullptr, kConfigSection, "ProfileBalancedInitialized", "1");
  if (ReadPresentRestoreRaw("ProfileBalancedInitialized") != "1") {
    notice = "Could not save first-install marker. Current settings were kept.";
    return false;
  }
  fresh_storage = false;
  first_install = {.pending = true, .before = state, .target = target,
                   .commit_epoch = profile_commit_epoch.load(), .reload_epoch = profile_reload_epoch.load(),
                   .supported = supported};
  state.selected = std::string(data::SLOT_IDS[1]);
  state.last_applied = Snapshot();
  state.last_applied.update(target);
  data::RemoveSlotMetadata(state.last_applied);
  state.slots[1].snapshot = target;
  state.slots[1].template_version = data::TEMPLATE_VERSION;
  Changed(true);
  first_install.configuration = ResetConfiguration();
  return true;
}

inline bool Request(Action action, int index = -1, reshade::api::effect_runtime* runtime = nullptr,
                    std::function<void(bool)> completion = {}) {
  if (applying || first_install.pending) return false;
  if (Resetting() || reset.recovery_failed) return false;
  if (interaction_busy && interaction_busy()) return false;
  if (!loaded || !writable || pending_action != Action::NONE) return false;
  SettleSlider(true);
  Observe();
  if (action == Action::SWITCH && (index < 0 || index >= 6 || !state.slots[index].populated)) {
    if (index >= 3 && index < 6) edit_index = index;
    notice = "Empty slot. Save current settings or copy an official profile to create it.";
    return false;
  }
  pending_context = {};
  if (runtime && index >= 0 && index < 3 && (action == Action::SWITCH || active == index)) {
    const auto window = ReadFrameGenerationWindow(runtime, MatchRuntimeOutput(runtime), SteadyNowNs());
    pending_context.fg = ReadPipelineEvidence(runtime, window.actual);
  }
  pending_action = action;
  pending_index = index;
  pending_completion = std::move(completion);
  if (dirty || Busy()) {
    Schedule(true);
    if (save_failed) {
      pending_action = Action::NONE;
      if (auto callback = std::exchange(pending_completion, {})) callback(false);
    }
  } else ExecuteAction();
  return true;
}

inline bool SlotAvailable(int index, std::string* error) {
  if (index < 0 || index >= 6 || !state.slots[index].populated) return false;
  try {
    const auto settings = ResolveSlot(index, state.slots[index]);
    return ValidateSnapshotFields(settings, error) && ValidateSnapshotCapability(settings, error, LitePlacement(index, state.slots[index]));
  } catch (const std::exception& exception) {
    if (error != nullptr) {
      *error = exception.what();
    }
    return false;
  }
}

struct SlotDisplayCache {
  data::Slot source;
  Json defaults = Json::object();
  Json settings = Json::object();
  std::string error;
  bool ready = false;
  bool valid = false;
  uint64_t rebuilds = 0;
};
inline std::array<SlotDisplayCache, 6> slot_display_cache;

// Cache only the saved payload and its field validation. Environment eligibility
// is checked on every draw; switching still resolves and validates a fresh target.
inline bool SlotDisplayAvailable(int index, std::string* error) {
  if (index < 0 || index >= 6 || !state.slots[index].populated) return false;
  const auto& slot = state.slots[index];
  auto& cached = slot_display_cache[index];
  if (!cached.ready || cached.source.populated != slot.populated
      || cached.source.template_version != slot.template_version
      || cached.source.overrides != slot.overrides || cached.source.snapshot != slot.snapshot
      || cached.defaults != defaults_snapshot) {
    cached.ready = true;
    cached.source = slot;
    cached.defaults = defaults_snapshot;
    cached.error.clear();
    ++cached.rebuilds;
    try {
      cached.settings = ResolveSlot(index, slot);
      cached.valid = ValidateSnapshotFields(cached.settings, &cached.error);
    } catch (const std::exception& exception) {
      cached.valid = false;
      cached.error = exception.what();
    }
  }
  if (!cached.valid) {
    *error = cached.error;
    return false;
  }
  return ValidateSnapshotCapability(cached.settings, error, LitePlacement(index, slot));
}

// Frame/hotkey entry point. Candidate selection is read-only; Request retains
// slider settling, dirty flush, transactional Apply and the existing Undo.
inline bool Cycle(bool custom, reshade::api::effect_runtime* runtime = nullptr) {
  if (!loaded || !ResetWritable() || Busy() || save_failed || first_install.pending
      || Resetting() || reset.recovery_failed || pending_action != Action::NONE
      || slot_task != SlotTask::NONE || (interaction_busy && interaction_busy())) return false;
  SettleSlider(true);
  Observe();
  const int begin = (custom ? 3 : 0);
  const int current = (active >= begin && active < begin + 3 ? active - begin : -1);
  bool populated = false;
  std::string error;
  for (int offset = 1; offset <= (custom ? 3 : 1); ++offset) {
    const int index = begin + (current + offset) % 3;
    if (!state.slots[index].populated || (custom && state.slots[index].snapshot.empty())) continue;
    populated = true;
    if (!SlotAvailable(index, &error)) continue;
    Request(Action::SWITCH, index, runtime);
    return applying || pending_action == Action::SWITCH
           || notice == "Profile applied. Runtime execution is pending confirmation.";
  }
  notice = (populated ? error : "Empty slot. Save current settings or copy an official profile to create it.");
  return false;
}

inline void RequestReset(int target, bool restore_official = false, bool clear_custom = false) {
  if (applying || first_install.pending) return;
  if (reset.recovery_failed) return;
  if (Resetting() || pending_action != Action::NONE) {
    reset_notice = "Another profile action is pending. Reset was not started.";
    return;
  }
  if (target < 0 || target > ui::menu_navigation::kResetFrameGen || !ResetWritable()) {
    reset_error.clear();
    reset_notice = "Reset unavailable: profile storage or game configuration is read-only.";
    return;
  }
  SettleSlider(true);
  Observe();
  const bool reset_slots = !ui::menu_navigation::IsPageReset(target) && !profiles::UsesBalancedPageReset(target);
  reset = {.phase = ResetPhase::FLUSH, .target = target,
           .restore_official = reset_slots && restore_official, .clear_custom = reset_slots && clear_custom};
  reset_error.clear();
  reset_notice = "Reset pending: saving previous profile changes.";
  if (dirty || Busy()) {
    Schedule(true);
  }
  reset.configuration = ResetConfiguration();
  reset.reload_epoch = profile_reload_epoch.load();
  reset.commit_epoch = profile_commit_epoch.load();
}

inline void RetryResetRecovery() {
  if (!reset.recovery_failed || Resetting() || Busy() || !loaded) return;
  const auto revision = state.revision;
  state = reset.before;
  state.revision = revision;
  reset.recovery_failed = false;
  reset.phase = ResetPhase::ROLLBACK;
  reset_notice = "Recovering previous profiles...";
  reset_error.clear();
  save_failed = false;
  Changed(true);
}

inline void Tick() {
  if (applying) return;
  struct PlacementUpdate {
    ~PlacementUpdate() { PublishPlacement(); }
  } placement_update;
  bool migrated_profile = false;
  {
    std::unique_lock lock(worker.mutex);
    if (worker.ready) {
      worker.ready = false;
      if (!worker.error.empty()) {
        notice = worker.error;
        save_failed = true;
        if (!worker.loading) state.revision = worker.pending.revision;
        if (worker.loading) writable = false;
        pending_action = Action::NONE;
        if (auto completion = std::exchange(pending_completion, {})) completion(false);
      } else if (worker.loading) {
        defaults_snapshot = Snapshot(true);
        state = std::move(worker.result);
        // A v0.6.0 manifest has no strategy extension. Its snapshots used the
        // saved preparation mode, including any ordinary limited residency.
        const auto restore_resource_strategy_default = [](Json* snapshot) {
          if (!snapshot->empty() && !snapshot->contains(presets::ADAPTIVE_RESOURCE_STRATEGY_KEY)) {
            (*snapshot)[presets::ADAPTIVE_RESOURCE_STRATEGY_KEY] = 0u;
          }
        };
        const auto restore_invalid_refinement = [](Json* settings) {
          const auto* key = kSetAmdFlowRefinement.key;
          if (const auto value = settings->find(key); value != settings->end() && !Validate(key, *value)) {
            *value = static_cast<uint32_t>(kSetAmdFlowRefinement.fallback);
          }
        };
        data::RemoveSlotMetadata(state.last_applied);
        for (size_t index = 0; index < state.slots.size(); ++index) {
          auto& slot = state.slots[index];
          if (slot.template_version < data::kFirstPipelineTemplateVersion) {
            restore_resource_strategy_default(&slot.snapshot);
            if (state.selected == data::SLOT_IDS[index]) restore_resource_strategy_default(&state.last_applied);
          }
          restore_invalid_refinement(&slot.snapshot);
          restore_invalid_refinement(&slot.overrides);
        }
        try {
          migrated_profile = data::MigrateEditAccumulation(&state, defaults_snapshot, Validate);
        } catch (const std::exception& exception) {
          // A failed in-memory migration must leave the original file intact.
          writable = false;
          notice = exception.what();
        }
        game_id = std::move(worker.id);
        storage_path = std::move(worker.path);
        const auto& display_name = state.slots[edit_index].name;
        std::memcpy(rename, display_name.c_str(), display_name.size() + 1);
        loaded = true;
        fresh_storage = worker.fresh;
        observed_snapshot = Snapshot();
        observed_epoch = profile_commit_epoch.load();
        observed_reload_epoch = profile_reload_epoch.load();
        active = worker.relocated ? -1 : AssociatedSlot(state, observed_snapshot);
        if (worker.relocated) notice = "Game location changed. Profiles were copied; current settings were kept.";
        else if (!state.selected.empty() && active < 0) notice = "Game settings changed elsewhere. The last selected profile was not reapplied.";
      } else {
        state.revision = worker.result.revision;
        dirty = serial != worker.saved_serial;
        save_failed = false;
      }
      worker.loading = false;
      worker.wake = presets::internal::Handle();
    }
  }
  if (migrated_profile) Changed(true);
  if (first_install.pending) {
    if (Busy()) return;
    const auto before = first_install.before;
    const auto revision = state.revision;
    const bool unchanged = profile_commit_epoch.load() == first_install.commit_epoch
                           && profile_reload_epoch.load() == first_install.reload_epoch
                           && ResetConfiguration() == first_install.configuration && ResetWritable();
    std::string capability_error;
    bool supported = false;
    if (!save_failed && !dirty && unchanged) {
      try {
        supported = first_install.supported(first_install.target, &capability_error);
      } catch (const std::exception& exception) {
        capability_error = exception.what();
      }
    }
    if (supported && !first_install.submitted) {
      first_install.submitted = true;
      pending_action = Action::SWITCH;
      pending_index = 1;
      ExecuteAction(false);
      if (applying) return;
    }
    const auto matches_request = [&] {
      for (const auto& [key, value] : first_install.target.items()) {
        if (data::SlotMetadata(key)) continue;
        const auto applied = state.last_applied.find(key);
        if (applied == state.last_applied.end() || *applied != value) return false;
      }
      return true;
    };
    if (first_install.submitted && active == 1 && Snapshot() == state.last_applied && matches_request()) {
      undo.before = before;
      if (first_install_startup && first_install_startup->deferred) notice = "Restart required";
      first_install = {};
      return;
    }
    // ApplySnapshot owns the existing batch rollback on failure. No setting has
    // been touched if the durable preparation or concurrent-edit check failed.
    state = before;
    state.revision = revision;
    active = -1;
    first_install = {};
    observed_snapshot = Snapshot();
    observed_epoch = profile_commit_epoch.load();
    notice = "First-install profile was not applied. Current settings were kept.";
    // Clear a prepared disk association after application failure/cancellation.
    // The marker and nonzero revision prevent retry even if this cleanup fails.
    if (!save_failed) {
      Changed(true);
    }
    return;
  }
  if (Resetting()) {
    if (!reset.submitted && reset.phase != ResetPhase::ROLLBACK && reset.error.empty()
        && (profile_reload_epoch.load() != reset.reload_epoch
            || profile_commit_epoch.load() != reset.commit_epoch
            || ResetConfiguration() != reset.configuration || !ResetWritable())) {
      reset.error = "Game configuration changed during reset. Reset was cancelled.";
    }
    if (Busy()) return;
    const auto finish = [&](bool restored) {
      if (restored) {
        const auto revision = state.revision;
        state = reset.before;
        state.revision = revision;
        active = (Snapshot() == state.last_applied ? reset.previous_active : -1);
        undo = reset.previous_undo;
        dirty = false;
      }
      observed_snapshot = Snapshot();
      observed_epoch = profile_commit_epoch.load();
      observed_reload_epoch = profile_reload_epoch.load();
      reset.phase = ResetPhase::NONE;
    };
    if (reset.phase == ResetPhase::FLUSH) {
      if (save_failed || !reset.error.empty()) {
        reset_notice = (reset.error.empty() ? "Reset failed: previous profile changes could not be saved." : reset.error);
        if (save_failed) {
          reset_error = notice;
        }
        if (!reset.error.empty()) {
          active = -1;
          observed_snapshot = Snapshot();
          observed_epoch = profile_commit_epoch.load();
          observed_reload_epoch = profile_reload_epoch.load();
        }
        reset.phase = ResetPhase::NONE;
        return;
      }
      if (dirty) {
        Schedule(true);
        return;
      }
      reset.before = state;
      reset.previous_active = active;
      reset.previous_undo = undo;
      try {
        reset.document = preset_ui::DefaultsDocument(reset.target);
        reset.detached = state;
        reset.detached.selected.clear();
        reset.detached.last_applied = Snapshot();
        for (const auto& [key, value] : reset.document.settings.items()) {
          if (Managed(key)) {
            reset.detached.last_applied[key] = value;
          }
        }
        if (reset.restore_official) {
          for (int index = 0; index < 3; ++index) {
            auto& slot = reset.detached.slots[index];
            data::ResetPictureOverrides(slot);
            data::UpdatePicture(slot, ResolveSlot(index, slot));
            slot.template_version = data::TEMPLATE_VERSION;
          }
        }
        if (reset.clear_custom) {
          for (int index = 3; index < 6; ++index) reset.detached.slots[index] = {};
        }
      } catch (const std::exception& exception) {
        reset_notice = "Reset failed.";
        reset_error = exception.what();
        reset.phase = ResetPhase::NONE;
        return;
      }
      active = -1;
      undo.available = false;
      state = reset.detached;
      reset.phase = ResetPhase::STORE;
      Changed(true);
      // Schedule owns and verifies this private binding. Its first successful
      // write is transaction metadata, not an external configuration edit.
      if (ReadPresentRestoreRaw("ProfileGameId") == game_id) {
        reset.configuration["ProfileGameId"] = game_id;
      }
      return;
    }
    if (reset.phase == ResetPhase::ROLLBACK) {
      if (save_failed) {
        // Retain both snapshots for recovery; do not let autosave overwrite the
        // proven detached document with an unconfirmed restoration.
        state = reset.detached;
        active = -1;
        dirty = false;
        reset.recovery_failed = true;
        reset_notice = "Profile rollback failed. Detached profiles and recovery snapshot were kept.";
        if (!reset_error.empty()) {
          reset_error += "\n";
        }
        reset_error += notice;
        finish(false);
      } else if (!dirty) {
        reset_notice = "Reset cancelled or failed. Previous profiles restored.";
        finish(true);
      }
      return;
    }
    if (save_failed) {
      reset_notice = "Reset failed: profile storage was not changed.";
      reset_error = notice;
      finish(true);
      return;
    }
    if (dirty) return;
    reset.detached = state;
    if (reset.error.empty() && !reset.submitted) {
      reset.submitted = true;
      Submit([](const auto& batch, auto* message) {
        return preset_ui::Apply(reset.document, true, false, message, false, nullptr, true,
                                nullptr, nullptr, nullptr, {}, batch);
      }, [](bool ok, const std::string& message, auto) {
        if (!ok) {
          reset.error = "Reset failed.";
          reset_error = message;
        }
      });
      if (applying) return;
    }
    if (reset.error.empty()) {
      if (Snapshot() != state.last_applied) {
        reset.error = "Reset failed: applied settings did not match the saved reset snapshot.";
      } else {
        if (reset.target == 2 || reset.target == 3 || reset.target == ui::menu_navigation::kResetGeneral) RestoreMonitorModeDefaults();
        reset_notice = (reset.clear_custom ? "Defaults restored." : "Defaults restored; custom profiles were kept.");
        finish(false);
        return;
      }
    }
    if (reset_error.empty()) {
      reset_error = reset.error;
    }
    const auto revision = state.revision;
    state = reset.before;
    state.revision = revision;
    reset.phase = ResetPhase::ROLLBACK;
    save_failed = false;
    Changed(true);
    return;
  }
  if (reset.recovery_failed) return;
  Observe();
  if (pending_action != Action::NONE && !dirty && !Busy()) ExecuteAction();
  if (dirty && writable && !save_failed && !Busy()) Schedule();
}

inline void PrepareBoundLoad(const std::optional<std::string>& id) {
  std::unique_lock lock(worker.mutex);
  if (!loaded && !worker.loading) worker.startup_id = id.value_or("");
}

// Device init and the first overlay share one read and one module reference.
inline bool StartLoadLocked(std::string id) {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(WorkerMain), &module)) {
    return false;
  }
  worker.id = std::move(id);
  worker.busy = worker.loading = true;
  if (HANDLE thread = CreateThread(nullptr, 0, WorkerMain, module, 0, nullptr)) {
    CloseHandle(thread);
    return true;
  }
  worker.busy = worker.loading = false;
  FreeLibrary(module);
  return false;
}

inline bool StartBoundLoad() {
  if (!sr::enabled.load() || bridge::IsCarrierProcess() || runtime_lock::DllMainScope::Active()) return false;
  std::unique_lock lock(worker.mutex, std::try_to_lock);
  if (!lock || worker.startup_id.empty() || worker.busy || worker.ready || shutting_down.load()) return false;
  // If startup fails, Initialize can still use the ordinary path.
  return StartLoadLocked(std::exchange(worker.startup_id, std::string{}));
}

inline void Initialize() {
  flush_profile_storage = []() {
    SettleSlider(true);
    Observe();
    Schedule(true);
  };
  Tick();
  if (loaded || !writable || Busy()) return;
  fresh_storage = false;
  const auto saved_id = ReadPresentRestoreRaw("ProfileGameId");
  std::unique_lock lock(worker.mutex);
  worker.startup_id.clear();
  if (worker.busy || worker.ready || shutting_down.load()) return;
  if (!StartLoadLocked(saved_id.value_or(""))) {
    writable = false;
    notice = "Could not start profile storage. Current settings were kept.";
  }
}

inline std::string Name(int index) {
  constexpr const char* LABELS[] = {"Lite", "Balanced", "Max", "Custom 1", "Custom 2", "Custom 3"};
  if (index < 0 || index >= 6) return ui::Tr("Current game settings");
  return (index >= 3 && state.slots[index].populated && !state.slots[index].name.empty() ? state.slots[index].name : ui::Tr(LABELS[index]));
}

inline void Assign(int index, const Json& settings, bool select = false) {
  if (first_install.pending) return;
  if (Resetting() || reset.recovery_failed) return;
  if (!loaded || !writable || index < 3 || index >= 6) return;
  for (const auto& [key, value] : settings.items()) {
    if (!Validate(key, value)) {
      notice = "Profile contains unsupported settings. Current settings were kept.";
      return;
    }
  }
  Observe();
  const auto before = state;
  const int previous_active = active;
  auto replacement = settings;
  data::KeepSlotMetadata(replacement, state.slots[index].snapshot);
  state.slots[index].snapshot = std::move(replacement);
  state.slots[index].populated = true;
  state.slots[index].template_version = data::TEMPLATE_VERSION;
  if (select) {
    active = index;
    state.selected = std::string(data::SLOT_IDS[index]);
    state.last_applied = Snapshot();
    observed_snapshot = state.last_applied;
  } else if (active == index) {
    active = -1;
    state.selected.clear();
  }
  undo = {.before = before, .after = state, .previous_active = previous_active, .available = true,
          .action_label = "Save current settings to this slot", .action_index = index};
  Changed(true);
  notice = "Custom slot saved. Select it to apply its settings.";
}

inline const char* SaveStatus() {
  if (!writable) return "Profile storage unavailable";
  if (!loaded) return "Loading profiles...";
  if (save_failed) return "Unsaved profile changes";
  if (Busy()) return "Saving...";
  if (dirty) return "Unsaved profile changes";
  return "Saved";
}

inline bool HasOverrides(const data::Slot& slot) {
  for (auto it = slot.overrides.begin(); it != slot.overrides.end(); ++it) {
    if (!data::SlotMetadata(it.key())) return true;
  }
  // Before a v4 official Slot is first applied, OfficialOverrides also
  // inherits explicit motion settings from its snapshot.
  return slot.template_version < data::kFirstPipelineTemplateVersion
      && std::ranges::any_of(data::SHARED_MOTION_KEYS, [&](const char* key) { return slot.snapshot.contains(key); });
}

inline std::string Summary() {
  std::string summary = Name(active);
  if (active < 0 && loaded && writable && !dirty && !Busy()) return summary;
  const char* status = SaveStatus();
  if (active >= 0 && active < 3 && !dirty && !Busy() && writable && !save_failed) {
    status = (HasOverrides(state.slots[active]) ? "Modified" : "Official defaults");
    if (notice == "Official defaults restored." && !HasOverrides(state.slots[active])) status = "Official defaults restored.";
  }
  return summary + " · " + ui::Tr(status);
}

inline void DrawSlotMenu(int index) {
  const bool populated = state.slots[index].populated;
  ImGui::BeginDisabled(!loaded || !writable || applying || pending_action != Action::NONE);
  const auto choose = [&](SlotTask task, const char* label, const char* id) {
    if (ui::ActionButton(ui::Tr(label), id)) {
      OpenSlotTask(task, index);
      ImGui::CloseCurrentPopup();
    }
    ui::ItemTooltip("%s", ui::Tr(label));
  };
  if (index < 3) {
    ImGui::BeginDisabled(!HasOverrides(state.slots[index]));
    choose(SlotTask::RESTORE, "Restore official defaults", "restore_profile");
    ImGui::EndDisabled();
    ui::ItemTooltip("%s", ui::Tr(!HasOverrides(state.slots[index])
        ? "This official profile has no personal changes." : "Restore only this official profile. Other profiles are kept."));
  } else {
    ImGui::BeginDisabled(!populated);
    choose(SlotTask::RENAME, "Rename slot", "Rename slot");
    ImGui::EndDisabled();
    ui::ItemTooltip("%s", ui::Tr(populated ? "Change only the slot display name." : "Create this slot first."));
    choose(SlotTask::COPY, "Copy from official profile", "Copy from official profile");
  }
  ImGui::BeginDisabled(!populated || dirty || Busy() || save_failed);
  choose(SlotTask::EXPORT, "Export profile", "Export profile");
  ImGui::EndDisabled();
  ui::ItemTooltip("%s", ui::Tr(!populated ? "Create this slot first."
      : (dirty || Busy() || save_failed) ? SaveStatus() : "Export the actual saved slot settings, including personal changes."));
  if (index >= 3) {
    choose(SlotTask::IMPORT, "Import profile", "Import profile");
    ImGui::BeginDisabled(!populated);
    choose(SlotTask::CLEAR, "Clear slot", "Clear slot");
    ImGui::EndDisabled();
    ui::ItemTooltip("%s", ui::Tr(populated ? "Running game settings and library files are kept." : "This slot is already empty."));
  }
  ImGui::EndDisabled();
}

inline void RenameSlot(int index, const std::string& value) {
  if (first_install.pending) return;
  if (Resetting() || reset.recovery_failed) return;
  if (!loaded || !writable || index < 3 || index >= 6 ||
      !state.slots[index].populated)
    return;
  if (value.empty() || value.size() >= sizeof(rename) ||
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                          static_cast<int>(value.size()), nullptr, 0) == 0) {
    notice = "Enter a nonempty slot name within the length limit.";
    return;
  }
  const auto before = state;
  state.slots[index].name = value;
  undo = {.before = before,
          .after = state,
          .previous_active = active,
          .available = true,
          .action_label = "Rename slot", .action_index = index};
  Changed(true);
  notice = "Slot renamed.";
}

inline void ClearSlot(int index) {
  if (first_install.pending) return;
  if (Resetting() || reset.recovery_failed) return;
  if (!loaded || !writable || index < 3 || index >= 6 ||
      !state.slots[index].populated)
    return;
  SettleSlider(true);
  Observe();
  const auto before = state;
  const int previous_active = active;
  state.slots[index] = {};
  if (active == index) {
    active = -1;
    state.selected.clear();
    observed_snapshot = Snapshot();
    observed_epoch = profile_commit_epoch.load();
  }
  undo = {.before = before,
          .after = state,
          .previous_active = previous_active,
          .available = true,
          .action_label = "Clear slot", .action_index = index};
  Changed(true);
  notice = "Slot cleared. Running game settings were kept.";
}

inline std::string SlotLabel(int index, bool compact = false) {
  const auto name = Name(index);
  const char* status = nullptr;
  if (state.slots[index].populated &&
      (dirty || Busy() || save_failed || !writable)) {
    status = SaveStatus();
  } else if (index < 3 && HasOverrides(state.slots[index])) {
    status = "Modified";
  } else if (!state.slots[index].populated) {
    status = "Empty slot";
  }
  if (status == nullptr)
    return name;
  if (compact) {
    // The whole slot name is more important than its old parenthetical.
    // A plus means this empty slot can be created; its existing tooltip gives
    // the full localized status and left/right click actions.
    if (std::string_view(status) == "Empty slot") return name + " +";
    if (save_failed)
      return name + " !";
    if (dirty || Busy())
      return name + " ...";
    if (std::string_view(status) == "Modified")
      return name + " *";
  }
  return name + " (" + ui::Tr(status) + ")";
}

inline void DrawSlotContext(int index, const std::string& unavailable) {
  const bool right_click = ImGui::IsItemClicked(ImGuiMouseButton_Right);
  if (right_click) {
    const auto menu = (slot_menu_bounds.size.x > 0.f ? slot_menu_bounds.position : ImGui::GetWindowPos());
    const auto size = (slot_menu_bounds.size.x > 0.f ? slot_menu_bounds.size : ImGui::GetWindowSize());
    slot_anchor = {.minimum = ImGui::GetItemRectMin(),
                   .maximum = ImGui::GetItemRectMax(),
                   .menu_minimum = menu,
                   .menu_maximum = ImVec2(menu.x + size.x, menu.y + size.y),
                   .valid = true};
  }
  if (!unavailable.empty()) {
    ui::UnavailableItemTooltip("%s\n%s", ui::Tr("Unavailable in current environment"), unavailable.c_str());
  } else {
    const char* recipes[] = {
      "Official template: one NR pass with model B and Default style. Before SR at 75% when available, otherwise Present at 50%.",
      "Official template: 1 Present pass, model B, scale 0.67, Default style.",
      "Official template: Present A at 100% with Cinematic style, then Present B at 100% with Default style; character mask 0.80 / 0.50."};
    std::string recommendation;
    if (index < 3) {
      recommendation += std::string("\n") + ui::Tr("DLSS Super Resolution") + " · " + ui::Tr("Recommended") + " · "
          + ui::Tr(kDlssSrTargetModes[data::RECOMMENDED_SR_MODES[index]]);
    }
    ui::ItemTooltip("%s\n%s\n%s%s%s%s%s%s", SlotLabel(index).c_str(),
                  ui::Tr(state.slots[index].populated
                             ? "Left-click to apply; right-click to manage."
                             : "Left-click to create; right-click to manage."),
                  ui::Tr(index < 3 && HasOverrides(state.slots[index]) &&
                                 !dirty && !Busy() && !save_failed
                             ? "Personal changes have been automatically saved."
                             : SaveStatus()),
                  (index < 3 ? "\n" : ""),
                  (index < 3 ? ui::Tr(recipes[index]) : ""), recommendation.c_str(),
                  (index < 3 && data::DEVELOPMENT_CANDIDATE ? "\n" : ""),
                  (index < 3 && data::DEVELOPMENT_CANDIDATE ? ui::Tr("Development candidate") : ""));
  }
  if (right_click) {
    ImGui::OpenPopup("slot_context");
  }
  const auto display = ImGui::GetIO().DisplaySize;
  const float margin = ImGui::GetFontSize();
  const char* official_labels[] = {"Restore official defaults", "Export profile"};
  const char* custom_labels[] = {"Rename slot", "Copy from official profile", "Export profile",
                                 "Import profile", "Clear slot"};
  float content_width = 0.f;
  const auto measure = [&](const char* label) {
    content_width = (std::max)(content_width, ImGui::CalcTextSize(ui::Tr(label)).x);
  };
  if (index < 3) {
    for (const char* label : official_labels) measure(label);
  } else {
    for (const char* label : custom_labels) measure(label);
  }
  const float padding = ImGui::GetStyle().WindowPadding.x * 2.f + ImGui::GetStyle().FramePadding.x * 2.f;
  const float width = (std::max)(1.f, (std::min)(content_width + padding, display.x - margin * 2.f));
  // Wrapped action buttons need an initial content width; auto-fit cannot grow
  // a popup whose labels were already wrapped to its provisional narrow width.
  ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.f),
      ImVec2(width, (std::max)(1.f, display.y - margin * 2.f)));
  if (ImGui::BeginPopup("slot_context")) {
    ImGui::SetWindowPos(SlotWindowPosition(slot_anchor, ImGui::GetWindowSize()));
    DrawSlotMenu(index);
    ImGui::EndPopup();
  }
}

// The actual localized title, management action and slot names determine the
// width of the six-button profile group. Keep its existing compact crossover.
inline float QuickMinimumWidth() {
  const auto& style = ImGui::GetStyle();
  const float gap = style.ItemSpacing.x;
  const float padding = style.FramePadding.x * 2.f;
  const float manage = ImGui::CalcTextSize(ui::Tr("Manage profiles")).x + padding;
  float title = 0.f;
  {
    ui::StyleScope heading;
    heading.FontSize(ui::ModuleFontSize());
    title = ImGui::CalcTextSize(ui::Tr("Pipeline profiles")).x;
  }
  float slot = 0.f;
  for (int i = 0; i < 6; ++i) {
    // Name includes user-named slots; compact status decoration uses the
    // existing profile vocabulary without re-running SaveStatus/HasOverrides.
    const auto label = Name(i) + (i >= 3 ? " +" : "");
    slot = (std::max)(slot, ImGui::CalcTextSize(label.c_str()).x + padding);
  }
  return (std::max)({ImGui::GetFontSize() * 18.f, 3.f * slot + 2.f * gap,
                           title + manage + gap, manage / .40f});
}

inline int creating_quick_slot = -1;

inline void ChooseQuickSlot(int index, reshade::api::effect_runtime* runtime) {
  if (index < 0 || index >= 6) return;
  if (index < 3 || state.slots[index].populated) {
    Request(Action::SWITCH, index, index < 3 ? runtime : nullptr);
  } else if (index >= 3) {
    creating_quick_slot = edit_index = index;
    ImGui::OpenPopup("create_custom_slot");
  }
}

inline void SetQuickSlotPopupWidth(float font) {
  const float width = (std::max)(1.f, (std::min)(font * 27.f,
      ImGui::GetIO().DisplaySize.x - ui::tokens::kCardPadding * 2.f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.f), ImVec2(width, ImGui::GetIO().DisplaySize.y * .9f));
}

inline void DrawCreateQuickSlot() {
  constexpr const char* labels[]{"Lite", "Balanced", "Max"};
  SetQuickSlotPopupWidth(ImGui::GetFontSize());
  if (ImGui::BeginPopup("create_custom_slot")) {
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextWrapped("%s", Name(creating_quick_slot).c_str());
    const bool empty =
        creating_quick_slot >= 3 && creating_quick_slot < 6 && !state.slots[creating_quick_slot].populated;
    ImGui::BeginDisabled(!empty || !loaded || !writable ||
                         pending_action != Action::NONE);
    if (ui::ActionButton(ui::Tr("Save current settings to this slot"),
                         "create_slot_current")) {
      SettleSlider(true);
      Assign(creating_quick_slot, CaptureCurrentSlot(), true);
      ImGui::CloseCurrentPopup();
    }
    if (ImGui::BeginMenu(ui::Tr("Copy from official profile"))) {
      ImGui::TextWrapped("%s", ui::Tr("Copies the original official template, "
                                      "without personal changes."));
      for (int i = 0; i < 3; ++i) {
        if (ImGui::MenuItem(ui::Tr(labels[i]))) {
          try {
            Assign(creating_quick_slot, OfficialTemplate(i));
            if (!save_failed && state.slots[creating_quick_slot].populated) {
              Request(Action::SWITCH, creating_quick_slot);
            }
          } catch (const std::exception& exception) {
            notice = exception.what();
          }
          ImGui::CloseCurrentPopup();
        }
      }
      ImGui::EndMenu();
    }
    ImGui::EndDisabled();
    if (!empty) {
      ImGui::TextWrapped(
          "%s",
          ui::Tr(
              "This slot is no longer empty. Review it in Manage profiles."));
    }
    if (ui::ActionButton(ui::Tr("Cancel"), "cancel_create_slot")) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
  }
}

// The title in either active modern host and Overview use the same slot
// switch, save transaction, environment policy and empty-slot creation dialog.
inline void DrawHeaderProfileSelector(reshade::api::effect_runtime* runtime,
                                      const std::string& caption, float width) {
  const bool enabled = loaded && writable && !applying && pending_action == Action::NONE;
  ImGui::BeginDisabled(!enabled);
  ImGui::SetNextItemWidth(width);
  const auto preview=ui::Ellipsize(caption.c_str(),(std::max)(1.f,
      width-ImGui::GetFrameHeight()-ImGui::GetStyle().FramePadding.x*2.f));
  int chosen=-1;
  const bool open=ImGui::BeginCombo("##header_profiles",preview.c_str());
  if (open) {
    constexpr const char* custom[]{"Custom 1","Custom 2","Custom 3"};
    for(int i=0;i<6;++i) {
      ImGui::PushID(i);
      std::string unavailable;
      const bool blocked=loaded&&state.slots[i].populated&&!SlotDisplayAvailable(i,&unavailable);
      std::string label=SlotLabel(i);
      if(i>=3 && Name(i)!=ui::Tr(custom[i-3])) label=std::string(ui::Tr(custom[i-3]))+": "+label;
      ImGui::BeginDisabled(blocked);
      if(ImGui::Selectable((label+"###header_profile_choice").c_str(),active==i))chosen=i;
      ImGui::EndDisabled();
      if(blocked)ui::UnavailableItemTooltip("%s",unavailable.c_str());
      ImGui::PopID();
    }
    ImGui::EndCombo();
  } else {
    ui::controller::Track("header_profiles",0,enabled,false,false);
    ui::ItemTooltip("%s",caption.c_str());
  }
  ImGui::EndDisabled();
  if(chosen>=0)ChooseQuickSlot(chosen,runtime);
  DrawCreateQuickSlot();
}

struct QuickButtonBand {
  float top = 0.f, bottom = 0.f;
};
inline bool DrawQuick(reshade::api::effect_runtime* runtime = nullptr, float width_limit = 0.f,
                      bool show_current_association = true, QuickButtonBand* button_band = nullptr) {
  Initialize();
  ImGui::PushID("nr_profiles");
  const float font = ImGui::GetFontSize();
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float available = (width_limit > 0.f ? (std::min)(width_limit, ImGui::GetContentRegionAvail().x)
                                               : ImGui::GetContentRegionAvail().x);
  const float start = ImGui::GetCursorPosX();
  const float manage_width = (std::min)(
      available * 0.40f, ImGui::CalcTextSize(ui::Tr("Manage profiles")).x +
                             ImGui::GetStyle().FramePadding.x * 2.f);
  {
    ui::StyleScope title;
    title.FontSize(ui::ModuleFontSize());
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(
        ui::Ellipsize(ui::Tr("Pipeline profiles"),
                      (std::max)(1.f, available - manage_width - gap))
            .c_str());
  }
  ui::ItemTooltip("%s", ui::Tr("Applies NR, DLSS SR, Scene Feed and frame generation together. Display settings and shortcuts stay unchanged."));
  ImGui::SameLine(start + available - manage_width);
  const auto manage_label = ui::Ellipsize(ui::Tr("Manage profiles"),
      (std::max)(1.f, manage_width - ImGui::GetStyle().FramePadding.x * 2.f)) + "###open_presets";
  const bool manage = ImGui::Button(manage_label.c_str(), ImVec2(manage_width, 0.f));
  ui::controller::Track("open_presets");
  ui::ItemTooltip("%s", ui::Tr("Manage profiles"));
  if (button_band) button_band->top = ImGui::GetCursorPosY();
  const bool profiles_enabled = loaded && writable && !applying && pending_action == Action::NONE;
  ImGui::BeginDisabled(!profiles_enabled);
  const char* labels[] = {"Lite", "Balanced", "Max"};
  int selected = -1;
  bool blocked[6]{};
  std::string unavailable[6];
  for (int i = 0; i < 6; ++i) {
    blocked[i] = loaded && state.slots[i].populated && !SlotDisplayAvailable(i, &unavailable[i]);
  }
  if (available < font * 18.f) {
    ImGui::SetNextItemWidth(available);
    const std::string preview = (active >= 0 && active < 3 ? SlotLabel(active, true) : ui::Tr("Official profiles"));
    if (ImGui::BeginCombo("##official_profiles",
                          ui::Ellipsize(preview.c_str(), available - font * 3.f).c_str())) {
      for (int i = 0; i < 3; ++i) {
        ImGui::PushID(i);
        ImGui::BeginDisabled(blocked[i]);
        if (ImGui::Selectable(SlotLabel(i).c_str(), active == i)) {
          selected = i;
        }
        ImGui::EndDisabled();
        DrawSlotContext(i, unavailable[i]);
        ImGui::PopID();
      }
      ImGui::EndCombo();
    } else ui::controller::Track("official_profiles", 0, profiles_enabled);
  } else {
    ImGui::PushID("##official_profiles");
    const float width = (available - gap * 2.f) / 3.f;
    for (int i = 0; i < 3; ++i) {
      if (i != 0) {
        ImGui::SameLine();
      }
      const auto label = SlotLabel(i, available < font * 35.f);
      ImGui::BeginDisabled(blocked[i]);
      if (ui::ProfileSlotButton(ui::Tr(labels[i]), label.c_str(),
                                ImVec2(width, 0.f), active == i, true)) {
        selected = i;
      }
      ui::controller::Track("official_profile", static_cast<unsigned>(i), profiles_enabled && !blocked[i]);
      ImGui::EndDisabled();
      // Each official context popup belongs to its stable segment identity.
      ImGui::PushID(labels[i]);
      DrawSlotContext(i, unavailable[i]);
      ImGui::PopID();
    }
    ImGui::PopID();
  }
  if (selected >= 0) {
    ChooseQuickSlot(selected, runtime);
  }
  const char* short_names[] = {"Custom 1", "Custom 2", "Custom 3"};
  int chosen_custom = -1;
  if (available < font * 18.f) {
    const std::string preview = (active >= 3 ? SlotLabel(active, true) : ui::Tr("My profiles"));
    ImGui::SetNextItemWidth(available);
    if (ImGui::BeginCombo(
            "##custom_profiles",
            ui::Ellipsize(preview.c_str(), available - font * 3.f).c_str())) {
      for (int i = 3; i < 6; ++i) {
        ImGui::PushID(i);
        const auto name = Name(i);
        const std::string label =
            std::string(ui::Tr(short_names[i - 3])) + ": " + name +
            (state.slots[i].populated
                 ? ""
                 : std::string(" · ") + ui::Tr("Empty slot"));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::BeginDisabled(blocked[i]);
        if (ImGui::Selectable("##custom_profile_choice", active == i, 0,
                              ImVec2(0.f, ImGui::GetTextLineHeight()))) {
          chosen_custom = i;
        }
        ImGui::GetWindowDrawList()->AddText(
            at, ImGui::GetColorU32(ImGuiCol_Text),
            ui::Ellipsize(label.c_str(), ImGui::GetContentRegionAvail().x)
                .c_str());
        ImGui::EndDisabled();
        DrawSlotContext(i, unavailable[i]);
        ImGui::PopID();
      }
      ImGui::EndCombo();
    } else ui::controller::Track("custom_profiles", 0, profiles_enabled);
  } else {
    const float width = (available - gap * 2.f) / 3.f;
    for (int i = 3; i < 6; ++i) {
      if (i != 3) {
        ImGui::SameLine();
      }
      ImGui::PushID(i);
      const auto label = SlotLabel(i, available < font * 35.f);
      ImGui::BeginDisabled(blocked[i]);
      if (ui::ProfileSlotButton("##custom_slot", label.c_str(),
                                ImVec2(width, 0.f), active == i)) {
        chosen_custom = i;
      }
      ui::controller::Track("custom_profile", static_cast<unsigned>(i), profiles_enabled && !blocked[i]);
      ImGui::EndDisabled();
      DrawSlotContext(i, unavailable[i]);
      ImGui::PopID();
    }
  }
  if(chosen_custom>=3)ChooseQuickSlot(chosen_custom,runtime);
  ImGui::EndDisabled();
  if (button_band) button_band->bottom = ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y;
  DrawCreateQuickSlot();
  if (show_current_association && active < 0 && loaded) {
    if (width_limit <= 0.f) ui::SameLineIfFits(ImGui::CalcTextSize(ui::Tr("Current game settings")).x);
    ImGui::TextDisabled("%s", ui::Tr("Current game settings"));
  }
  const bool restore = slot_task == SlotTask::RESTORE;
  if (restore) {
    slot_task = SlotTask::NONE;
  }
  static int restoring = -1;
  if (restore) {
    restoring = task_index;
    ImGui::OpenPopup("###restore_profile_confirm");
  }
  SetQuickSlotPopupWidth(font);
  bool restore_open = true;
  if (ImGui::BeginPopupModal(
          (std::string(ui::Tr("Restore official defaults?")) +
           "###restore_profile_confirm")
              .c_str(),
          &restore_open,
          ImGuiWindowFlags_AlwaysAutoResize |
              ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextWrapped("%s",
                       ui::Tr("Personal changes to this official profile will "
                              "be cleared. Other profiles are kept."));
    if (ui::ActionButton(ui::Tr("Cancel"), "cancel_restore") ||
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::CloseCurrentPopup();
    }
    ui::SameLineIfFits(ImGui::CalcTextSize(ui::Tr("Restore")).x +
                       ImGui::GetStyle().FramePadding.x * 2.f);
    if (ui::ActionButton(ui::Tr("Restore"), "confirm_restore")) {
      Request(Action::RESTORE, restoring, runtime);
      ImGui::CloseCurrentPopup();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
  }
  const bool important =
      !notice.empty() &&
      notice != "Profile applied. Runtime execution is pending confirmation." &&
      notice != "Slot renamed." && notice != "Official defaults restored." &&
      notice != "Custom slot saved. Select it to apply its settings." &&
      notice != "Profile action undone. Later edits were kept." &&
      notice != "Slot cleared. Running game settings were kept.";
  bool fallback = false;
  if (active >= 0) {
    RuntimeLock lock(runtime_mutex);
    if (!direct_runtime_requirements.dual_models) {
      const auto& saved = state.slots[active].snapshot;
      for (const auto key :
           {"NRPreset", "NRPass2Preset", "NRPass3Preset", "NRPass4Preset"}) {
        fallback |= saved.contains(key) && saved[key] == 2;
      }
    }
  }
  if (fallback) {
    const char* message =
        ui::Tr("Unsupported model requests are preserved; the runtime uses the "
               "existing fallback policy.");
    ImGui::TextUnformatted(ui::Ellipsize(message, available).c_str());
    ui::ItemTooltip("%s", message);
  }
  if (important) {
    ui::StyleScope warning;
    warning.Color(ImGuiCol_Text, ui::CurrentTheme().warn);
    ImGui::TextUnformatted(
        ui::Ellipsize(ui::Tr(notice.c_str()), available).c_str());
    ui::ItemTooltip("%s", ui::Tr(notice.c_str()));
  }
  if (dirty && !Busy() &&
      ui::ActionButton(ui::Tr("Retry saving profiles"), "retry_profiles")) {
    Schedule(true);
  }
  ImGui::PopID();
  return manage;
}

inline void DrawCustomTools() {
  Initialize();
  ImGui::BeginDisabled(!loaded || !writable || applying || pending_action != Action::NONE);
  const char* targets[] = {"Custom 1", "Custom 2", "Custom 3"};
  ImGui::SetNextItemWidth(-1.f);
  const int chosen = ui::Segmented("##profile_target", targets, 3, edit_index - 3, nullptr);
  if (chosen >= 0) {
    edit_index = chosen + 3;
    confirm_replace = false;
    const auto& value = state.slots[edit_index].name;
    std::memcpy(rename, value.c_str(), (std::min)(sizeof(rename), value.size() + 1));
  }
  ImGui::TextWrapped("%s: %s", ui::Tr("Custom slot"), Name(edit_index).c_str());
  if (!state.slots[edit_index].populated) ImGui::TextWrapped("%s", ui::Tr("Empty slot"));
  ImGui::SetNextItemWidth(-1.f);
  ImGui::PushID(edit_index);
  ui::text_input::DrawLabeled(ui::Tr("Slot display name"), rename, sizeof(rename));
  ImGui::PopID();
  if (ui::ActionButton(ui::Tr("Rename slot"), "rename_slot")) {
    RenameSlot(edit_index, rename);
  }
  ui::Checkbox(ui::Tr("Confirm replacing or clearing this slot"), &confirm_replace);
  ImGui::BeginDisabled(state.slots[edit_index].populated && !confirm_replace);
  if (ui::ActionButton(ui::Tr("Save current game settings to slot"), "save_current_slot")) {
    SettleSlider(true);
    Assign(edit_index, CaptureCurrentSlot(), true);
  }
  const char* sources[] = {"Lite", "Balanced", "Max"};
  ImGui::SetNextItemWidth(-1.f);
  const int source = ui::Segmented("##copy_official", sources, 3, copy_official, nullptr);
  if (source >= 0) copy_official = source;
  if (ui::ActionButton(ui::Tr("Copy official profile to slot"), "copy_official_slot")) {
    try {
      Assign(edit_index, OfficialTemplate(copy_official));
    } catch (const std::exception& exception) {
      notice = exception.what();
    }
  }
  if (ui::ActionButton(ui::Tr("Clear slot"), "clear_slot")) {
    ClearSlot(edit_index);
  }
  ImGui::EndDisabled();
  ImGui::BeginDisabled(!state.slots[edit_index].populated);
  if (ui::ActionButton(ui::Tr("Save or share this slot"), "share_slot")) {
    share_request = presets::SlotDocument({{"name", Name(edit_index)}}, state.slots[edit_index].snapshot);
  }
  ImGui::EndDisabled();
  ImGui::EndDisabled();
  ImGui::TextWrapped("%s", ui::Tr(SaveStatus()));
  if (!notice.empty()) ImGui::TextWrapped("%s", ui::Tr(notice.c_str()));
}
}  // namespace profile_ui
