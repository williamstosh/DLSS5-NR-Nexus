/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "../driver_game_settings.hpp"
#include "../streamline_driver_takeover.hpp"
#include "../temporal/dlss_mfg_live_rate.hpp"
#include "widgets.hpp"

namespace renodx::addons::dlss5::ui::driver_settings {

namespace drs = driver_game_settings;
namespace takeover = streamline_driver_takeover;
inline std::atomic_uint32_t managed_reflex_fps{0};
inline std::atomic_bool managed_reflex{false};
struct Operation {
  decltype(&drs::Read) read;
  decltype(&drs::Write) write;
  decltype(&drs::WriteEndpoint) write_endpoint = drs::WriteEndpoint;
  std::optional<drs::Endpoint> endpoint;
  std::optional<drs::Kind> kind;
  std::optional<uint32_t> value;
  bool select_global = false;
  HMODULE module = nullptr;
  std::atomic_bool done = false;
  std::optional<int32_t> write_status;
  drs::Snapshot snapshot;
  std::optional<takeover::Request> management;
  std::filesystem::path journal;
  takeover::Result management_result;

  void ConfirmFpsReadback() noexcept {
    const bool source = endpoint == drs::Endpoint::SOURCE;
    const auto& fps = source ? snapshot.source_fps : snapshot.fps;
    const auto status = source ? snapshot.source_status : snapshot.status;
    const bool confirmed = status == 0 && fps.status == 0 && fps.value <= drs::kMaxFps;
    if (kind == drs::Kind::FPS_LIMIT && write_status == 0) {
      const bool missing = status == 0 && drs::IsMissing(fps);
      const bool matches = value ? (confirmed && !fps.inherited && *value == fps.value)
                                 : (missing || (confirmed && fps.inherited));
      if (!matches) write_status = -1;
    }
    // The Streamline limiter belongs to the process presenting the output.
    if (source) return;
    // The Global preview cannot confirm the effective application setting.
    if (!confirmed || !write_status || write_status == 0) {
      drs::saved_limit.store(confirmed ? fps.value : UINT32_MAX, std::memory_order_release);
    }
  }

  static void CALLBACK Run(PTP_CALLBACK_INSTANCE instance, void* context) noexcept {
    std::unique_ptr<std::shared_ptr<Operation>> reference(static_cast<std::shared_ptr<Operation>*>(context));
    auto& op = **reference;
    // Keep the code and DRS session alive even if the overlay is closed or the add-on is unloaded.
    FreeLibraryWhenCallbackReturns(instance, op.module);
    try {
      if (op.management) {
        op.management_result = takeover::Update(op.journal, *op.management);
      } else {
        if (op.kind) {
          op.write_status = op.endpoint ? op.write_endpoint(*op.endpoint, op.snapshot, *op.kind, op.value)
                                        : op.write(*op.kind, op.value);
        }
        op.snapshot = op.read();
      }
    } catch (...) {
      op.snapshot.status = -1;
      if (op.management) op.management_result = {.status = takeover::Status::FAILED, .error = -1};
      if (op.kind) op.write_status = -1;
    }
    if (op.management) {
      if (op.management_result.driver_cap != UINT32_MAX || op.management_result.status != takeover::Status::WAITING)
        drs::saved_limit.store(op.management_result.driver_cap, std::memory_order_release);
    } else {
      op.ConfirmFpsReadback();
    }
    op.done.store(true, std::memory_order_release);
  }
};

struct CapEditor {
  bool editing = false;
  int custom = 120;
};

constexpr uint32_t DriverIntervalUs(uint32_t fps) noexcept {
  return fps != 0 && fps <= drs::kMaxFps ? (1'000'000u + fps / 2) / fps : 0;
}

struct State {
  decltype(&drs::Read) read = drs::Read;
  decltype(&drs::Write) write = drs::Write;
  decltype(&drs::WriteEndpoint) write_endpoint = drs::WriteEndpoint;
  drs::Endpoint endpoint = drs::Endpoint::OUTPUT;
  drs::Snapshot snapshot;
  int last_frame = -1;
  std::optional<int32_t> write_status;
  CapEditor limit;
  CapEditor source_limit, reflex_limit;
  bool reflex = false;
  std::shared_ptr<Operation> pending;
  takeover::Result management;
  takeover::Action queued_management = takeover::Action::TICK;
  std::wstring approved_identity;
  uint64_t last_management_tick = 0;
  bool last_route_selected = false;

  void QueueManagement(takeover::Action action) {
    queued_management = action;
    approved_identity = action == takeover::Action::APPROVE_SHARED ? management.profile_identity : std::wstring{};
  }

  bool ManagementTickDue(bool selected, uint64_t now) const {
    if (Busy()) return false;
    if (queued_management != takeover::Action::TICK || selected != last_route_selected || last_management_tick == 0) return true;
    return (selected || management.owned || management.restart_required)
        && now - last_management_tick >= 10000;
  }

  void StartManagement(const std::filesystem::path& base, takeover::Request request, uint64_t now) {
    if (pending) return;
    auto next = std::make_shared<Operation>();
    request.action = queued_management;
    request.approved_identity = approved_identity;
    next->management = std::move(request);
    next->journal = takeover::JournalPath(base);
    auto reference = std::make_unique<std::shared_ptr<Operation>>(next);
    last_management_tick = now;
    last_route_selected = next->management->route_selected;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Operation::Run), &next->module)) {
      if (TrySubmitThreadpoolCallback(Operation::Run, reference.get(), nullptr)) {
        reference.release();
        pending = std::move(next);
        queued_management = takeover::Action::TICK;
        approved_identity.clear();
        return;
      }
      FreeLibrary(next->module);
    }
    management.status = takeover::Status::FAILED;
  }

  bool Busy() const { return pending != nullptr; }
  bool RestoringGlobal() const { return pending && pending->select_global; }

  void Start(std::optional<drs::Kind> kind = {}, std::optional<uint32_t> value = {}, bool select_global = false,
             std::optional<drs::Endpoint> target = {}) {
    if (pending) return;
    if (target) {
      const auto& profile = *target == drs::Endpoint::SOURCE ? snapshot.source_profile : snapshot.output_profile;
      if (!drs::Editable(profile.access) || (kind != drs::Kind::VSYNC && kind != drs::Kind::FPS_LIMIT)) {
        write_status = -1;
        return;
      }
    }
    auto next = std::make_shared<Operation>();
    next->read = read;
    next->write = write;
    if (target) {
      next->write_endpoint = write_endpoint;
      next->endpoint = target;
      next->snapshot = snapshot;
    }
    next->kind = kind;
    next->value = value;
    next->select_global = select_global && !target;
    auto reference = std::make_unique<std::shared_ptr<Operation>>(next);
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Operation::Run), &next->module)) {
      if (TrySubmitThreadpoolCallback(Operation::Run, reference.get(), nullptr)) {
        reference.release();
        pending = std::move(next);
        return;
      }
      FreeLibrary(next->module);
    }
    if (kind) write_status = -1;
    else snapshot.status = -1;
  }

  bool Poll() {
    if (!pending || !pending->done.load(std::memory_order_acquire)) return false;
    if (pending->management) {
      management = std::move(pending->management_result);
      if (management.driver_cap != UINT32_MAX) snapshot.fps = management.driver_setting;
      managed_reflex_fps.store(management.migrated_fps, std::memory_order_relaxed);
      managed_reflex.store(management.manages_reflex, std::memory_order_release);
      pending.reset();
      return false;
    }
    snapshot = std::move(pending->snapshot);
    write_status = pending->endpoint && pending->endpoint != endpoint ? std::nullopt : pending->write_status;
    if (pending->kind == drs::Kind::FPS_LIMIT && pending->write_status == 0) {
      (pending->endpoint == drs::Endpoint::SOURCE ? source_limit : limit).editing = false;
    }
    const bool restored_global = pending->select_global && write_status == 0;
    pending.reset();
    return restored_global;
  }
};
inline State state;

inline void DrawManagement(bool selected) {
  if (bridge::IsCarrierProcess()) return;
  const auto& managed = state.management;
  if (!selected && !managed.owned && !managed.restart_required) return;
  using takeover::Status;
  if (managed.restart_required) {
    ImGui::TextWrapped("%s", Tr(managed.driver_cap == 0
        ? "Driver cap is off. Restart the game to apply."
        : "Driver cap changed. Restart the game to apply."));
    if (managed.restoring && managed.restore_reflex_unavailable) {
      ImGui::TextWrapped("%s", Tr("The restored cap is pending and Reflex cannot currently apply it."));
    } else if (managed.restoring && managed.manages_reflex) {
      ImGui::TextWrapped("%s", Tr("Nexus retains the Reflex cap until restart."));
    }
  }
  const auto* message = [&]() -> const char* {
    switch (managed.status) {
      case Status::READY: return Tr("Reflex manages the FPS limit.");
      case Status::SHARED: return Tr("This driver profile may be shared. Review its applications before taking over.");
      case Status::UNSUPPORTED_CAP: return Tr("The existing driver cap cannot be migrated to Reflex.");
      case Status::CONFLICT: return Tr("The driver cap was changed outside Nexus. Review it before taking over again.");
      case Status::FAILED: return Tr("Automatic FPS limit management could not be completed.");
      case Status::REFLEX_FAILED: return Tr("Reflex could not apply the migrated cap. The original driver setting was restored.");
      case Status::DISABLED: return Tr("Automatic driver cap management is off.");
      case Status::WAITING: return managed.restoring ? nullptr : Tr("Waiting for an active Nexus Streamline output.");
      default: return nullptr;
    }
  }();
  if (message) ImGui::TextWrapped("%s", message);
  if (managed.status == Status::FAILED && managed.error)
    ImGui::TextDisabled("DRS: %d", managed.error);
  if (managed.status == Status::SHARED) {
    for (const auto& name : managed.applications) {
      const auto size = WideCharToMultiByte(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), nullptr, 0, nullptr, nullptr);
      std::string utf8(size, '\0');
      if (size && WideCharToMultiByte(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), utf8.data(), size, nullptr, nullptr))
        ImGui::BulletText("%s", utf8.c_str());
    }
  }
  ImGui::BeginDisabled(state.Busy());
  if (managed.status == Status::SHARED) {
    if (ActionButton(Tr("Take over this shared profile"), "approve_shared_drs"))
      state.QueueManagement(takeover::Action::APPROVE_SHARED);
  } else if (managed.status == Status::DISABLED || managed.status == Status::CONFLICT
      || managed.status == Status::FAILED || managed.status == Status::REFLEX_FAILED || managed.status == Status::UNSUPPORTED_CAP) {
    if (selected && ActionButton(Tr("Enable automatic FPS limit management"), "takeover_drs"))
      state.QueueManagement(takeover::Action::ENABLE);
  }
  if (managed.enabled && managed.status != Status::UNKNOWN) {
    if (ActionButton(Tr("Stop managing and restore driver cap"), "restore_drs"))
      state.QueueManagement(takeover::Action::DISABLE);
    if (managed.owned && ActionButton(Tr("Keep current driver cap and stop managing"), "release_drs"))
      state.QueueManagement(takeover::Action::RELEASE);
  }
  ImGui::EndDisabled();
}

template <typename Commit>
inline void DrawCap(CapEditor* editor, const drs::Setting& setting, bool reflex, Commit commit) {
  using Cap = temporal_backend::dlss_mfg::VrrPreset;
  constexpr auto& caps = temporal_backend::dlss_mfg::VRR_PRESETS;
  const auto cap_label = [](Cap cap) { return std::format("{} FPS ({} Hz)", cap.fps, cap.hz); };
  const auto fps = setting.value;
  std::string fps_label = (fps == 0 ? Tr("Off") : std::format("{} FPS ({})", fps, Tr("Custom")));
  bool custom = !setting.inherited && fps != 0;
  for (const auto cap : caps) {
    if (fps == static_cast<uint32_t>(cap.fps)) {
      fps_label = cap_label(cap);
      custom = false;
    }
  }
  const auto global_label = [](const drs::Setting& global) {
    if (global.status != 0) return std::string(Tr("Global"));
    return std::format("{} ({})", Tr("Global"), global.value ? std::format("{} FPS", global.value) : Tr("Off"));
  };
  if (setting.inherited) fps_label = global_label(setting);
  const bool known = setting.status == 0 || drs::IsMissing(setting);
  const bool driver_cap = !reflex;
  if (ImGui::BeginCombo("##driver_fps", known ? fps_label.c_str() : Tr("Unknown"), ImGuiComboFlags_HeightLarge)) {
    if (!state.management.manages_reflex && !(reflex && bridge::IsCarrierProcess())) {
      ImGui::BeginDisabled(reflex && (state.Busy() || !drs::CanEditFps(state.snapshot)));
      if (ImGui::Selectable(global_label(state.snapshot.global_fps).c_str(), setting.inherited)) {
        editor->editing = false;
        commit(std::nullopt);
      }
      if (reflex) ItemTooltip("%s", Tr("Global restores the NVIDIA driver setting and switches to driver limiting."));
      ImGui::EndDisabled();
    }
    const bool off = !setting.inherited && fps == 0;
    if (ImGui::Selectable(Tr("Off"), off)) {
      editor->editing = false;
      if (!off || driver_cap) commit(0);
    }
    ImGui::TextDisabled("%s", Tr("VRR cap"));
    for (const auto cap : caps) {
      const bool selected = !setting.inherited && static_cast<uint32_t>(cap.fps) == fps;
      if (ImGui::Selectable(cap_label(cap).c_str(), selected)) {
        editor->editing = false;
        if (!selected || driver_cap) commit(static_cast<uint32_t>(cap.fps));
      }
    }
    // A profile can contain an out-of-range value set by another tool.
    // Show the actual cap without offering to write that cached value back.
    const bool editable = temporal_backend::dlss_mfg::SupportsFps(fps);
    if (custom) {
      ImGui::BeginDisabled(!editable);
      if (ImGui::Selectable(fps_label.c_str(), true)) {
        editor->editing = false;
        if (driver_cap && editable) commit(fps);
      }
      ImGui::EndDisabled();
    }
    if (ImGui::Selectable(Tr("Custom"), editor->editing)) {
      editor->custom = (editable ? static_cast<int>(fps) : 120);
      editor->editing = true;
    }
    ImGui::EndCombo();
  }
  if (editor->editing) {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.f);
    ImGui::InputInt("##driver_custom_fps", &editor->custom, 0, 0);
    const bool enter = ImGui::IsItemDeactivated()
        && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
    ImGui::SameLine();
    const bool valid = temporal_backend::dlss_mfg::SupportsFps(static_cast<uint32_t>(editor->custom));
    ImGui::BeginDisabled(!valid);
    const bool apply = ImGui::Button(std::format("{}###driver_apply", Tr("Apply")).c_str());
    ImGui::EndDisabled();
    ImGui::SameLine();
    const bool cancel = ImGui::Button(std::format("{}###driver_cancel", Tr("Cancel")).c_str());
    ImGui::TextDisabled("20-1000 FPS");
    if (cancel) {
      editor->editing = false;
    } else if (valid && (apply || enter)) {
      editor->editing = false;
      commit(static_cast<uint32_t>(editor->custom));
    }
  }
}

inline void DrawVsync(bool streamline, const drs::Setting& setting, bool editable,
                      std::optional<drs::Endpoint> endpoint = {}) {
  const std::array modes{streamline ? "On by default" : "App controlled", "Force off", "Force on", "Fast Sync"};
  std::string sync = std::format("0x{:08X}", setting.value);
  for (size_t i = 0; i < modes.size(); ++i) {
    if (setting.value == drs::kVsyncValues[i]) sync = Tr(modes[i]);
  }
  if (setting.status != 0) sync = Tr(drs::IsMissing(setting) ? "Global" : "Unknown");
  else if (setting.inherited) sync = std::format("{} ({})", Tr("Global"), sync);
  RowLabel("Driver V-Sync");
  ImGui::BeginDisabled(!editable || state.Busy());
  if (ImGui::BeginCombo("##driver_vsync", sync.c_str())) {
    const bool inherited = setting.inherited || drs::IsMissing(setting);
    if (ImGui::Selectable(Tr("Global"), inherited) && !inherited) {
      state.Start(drs::Kind::VSYNC, {}, false, endpoint);
    }
    for (size_t i = 0; i < modes.size(); ++i) {
      const bool selected = !inherited && setting.value == drs::kVsyncValues[i];
      if (ImGui::Selectable(Tr(modes[i]), selected) && !selected) {
        state.Start(drs::Kind::VSYNC, drs::kVsyncValues[i], false, endpoint);
      }
    }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();
}

inline void DrawCarrierProfile(bool streamline) {
  const auto& snapshot = state.snapshot;
  const auto label = [&](drs::Endpoint target) {
    const bool source = target == drs::Endpoint::SOURCE;
    const auto pid = source ? snapshot.source_profile.pid : snapshot.output_profile.pid;
    return std::format("{}  {}", Tr(source ? "Game PID" : "Display PID"), pid ? std::to_string(pid) : "—");
  };
  RowLabel("Driver profile", "Settings apply to all instances of the selected executable. Global uses the inherited value.");
  ImGui::BeginDisabled(state.Busy());
  if (ImGui::BeginCombo("##driver_profile", label(state.endpoint).c_str())) {
    for (const auto target : {drs::Endpoint::SOURCE, drs::Endpoint::OUTPUT}) {
      if (ImGui::Selectable(label(target).c_str(), target == state.endpoint) && target != state.endpoint) {
        state.endpoint = target;
        state.write_status.reset();
      }
    }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();

  const bool source = state.endpoint == drs::Endpoint::SOURCE;
  const auto& profile = source ? snapshot.source_profile : snapshot.output_profile;
  const auto& vsync = source ? snapshot.source_vsync : snapshot.vsync;
  const auto& fps = source ? snapshot.source_fps : snapshot.fps;
  const int status = source ? snapshot.source_status : snapshot.status;
  const bool editable = status == 0 && drs::Editable(profile.access);
  if (!state.Busy() && !editable) {
    if (status != 0) ImGui::TextWrapped("%s (%d)", Tr("NVIDIA driver profile unavailable."), status);
    else ImGui::TextWrapped("%s", Tr("This profile is read-only. Changes require a dedicated profile for this executable path."));
  }
  ImGui::PushID(source ? "source_profile" : "output_profile");
  const auto field = [](const drs::Setting& reading) {
    return reading.status == 0 ? std::to_string(reading.value) : std::string("—");
  };
  RowLabel("VRR policy", "Driver values for mode, override, request and state. Active VRR depends on the display and presentation mode.");
  ImGui::TextUnformatted(std::format("{} / {} / {} / {}", field(profile.vrr_mode), field(profile.vrr_override),
                                    field(profile.vrr_request), field(profile.vrr_state)).c_str());
  DrawVsync(streamline && !source, vsync, editable && (vsync.status == 0 || drs::IsMissing(vsync)), state.endpoint);
  RowLabel("Driver FPS limit");
  ImGui::BeginDisabled(state.Busy() || !editable || !((fps.status == 0 && fps.value <= drs::kMaxFps) || drs::IsMissing(fps)));
  DrawCap(source ? &state.source_limit : &state.limit, fps, false, [&](std::optional<uint32_t> value) {
    state.Start(drs::Kind::FPS_LIMIT, value, false, state.endpoint);
  });
  ImGui::EndDisabled();
  ImGui::PopID();
}

enum class View { ALL, DRIVER_PROFILE, LOW_LATENCY };

template <typename DrawMethod>
inline void Draw(bool streamline, std::optional<uint32_t> reflex, DrawMethod draw_method, void (*commit_reflex)(uint32_t),
                 View view = View::ALL) {
  const bool profile = view != View::LOW_LATENCY;
  const bool low_latency = view != View::DRIVER_PROFILE;
  const int frame = ImGui::GetFrameCount();
  // DRS loads the driver database. Only query on entry, explicit refresh or after an edit.
  if (state.last_frame < 0 || frame < state.last_frame || frame > state.last_frame + 1) {
    state.Start();
    state.limit.editing = state.source_limit.editing = state.reflex_limit.editing = false;
    state.write_status.reset();
  }
  state.last_frame = frame;
  const auto& snapshot = state.snapshot;
  const bool gsync_ok = snapshot.status == 0 && snapshot.gsync.status == 0;
  const bool vsync_ok = snapshot.status == 0 && snapshot.vsync.status == 0;
  const bool fps_ok = drs::CanEditFps(snapshot);
  const bool carrier = bridge::IsCarrierProcess();
  if (carrier) {
    if (streamline && low_latency) {
      RowLabel("Streamline FPS limit");
      draw_method();
      if (reflex) {
        RowLabel("NVIDIA Reflex");
        ImGui::PushID("carrier_reflex");
        DrawCap(&state.reflex_limit, {.value = *reflex, .inherited = false, .status = 0}, true,
                [&](std::optional<uint32_t> fps) {
                  if (fps) commit_reflex(*fps);
                });
        ImGui::PopID();
      } else {
        state.reflex_limit.editing = false;
      }
    }
    if (profile) DrawCarrierProfile(streamline);
  } else {
    if (profile) {
      if (snapshot.app_count > 1) {
        ImGui::TextWrapped(Tr("This driver profile is shared by %u executables."), snapshot.app_count);
      }
      constexpr const char* gsync_help = "Enabled lets this game use G-SYNC when it is enabled for your display. Disabled turns it off for this game profile.";
      RowLabel("Driver G-SYNC", gsync_help);
      ImGui::BeginDisabled(!gsync_ok || state.Busy());
      if (ImGui::BeginCombo("##driver_gsync", gsync_ok ? Tr(snapshot.gsync.value ? "Enabled" : "Disabled") : Tr("Unknown"))) {
        if (ImGui::Selectable(Tr("Enabled"), snapshot.gsync.value == drs::kGsyncEnabled)
            && (snapshot.gsync.value != drs::kGsyncEnabled || !snapshot.gsync.inherited)) {
          state.Start(drs::Kind::GSYNC, drs::kGsyncEnabled);
        }
        if (ImGui::Selectable(Tr("Disabled"), snapshot.gsync.value == drs::kGsyncDisabled)
            && snapshot.gsync.value != drs::kGsyncDisabled) {
          state.Start(drs::Kind::GSYNC, drs::kGsyncDisabled);
        }
        ImGui::EndCombo();
      }
      ImGui::EndDisabled();
      DrawVsync(streamline, snapshot.vsync, vsync_ok);
    }

    const bool apply_reflex = reflex.has_value();
    if (std::exchange(state.reflex, apply_reflex) != apply_reflex) {
      state.limit.editing = false;
      // An earlier driver-save confirmation next to the Reflex value would
      // incorrectly suggest that changing this cap requires a restart.
      if (apply_reflex && state.write_status == 0) state.write_status.reset();
    }
    const bool show_method = streamline && low_latency;
    const bool show_cap = (apply_reflex && low_latency) || (!apply_reflex && profile);
    if (show_method || show_cap) {
      RowLabel(show_method ? "Streamline FPS limit" : "Driver FPS limit");
    }
    if (show_method) {
      const auto width = ImGui::CalcItemWidth();
      const auto spacing = ImGui::GetStyle().ItemSpacing.x;
      const auto method_width = (std::max)(ImGui::CalcTextSize(Tr("NVIDIA Reflex")).x,
                                          ImGui::CalcTextSize(Tr("NVIDIA driver")).x)
          + ImGui::GetFrameHeight() + 2.f * ImGui::GetStyle().FramePadding.x;
      const bool fits = show_cap && width >= method_width + spacing + 9.f * ImGui::GetFontSize();
      ImGui::SetNextItemWidth(fits ? method_width : width);
      ImGui::BeginDisabled(state.RestoringGlobal() || state.management.manages_reflex);
      draw_method();
      ImGui::EndDisabled();
      if (fits) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width - method_width - spacing);
      } else if (show_cap) {
        RowLabel("");
      }
    }
    if (show_cap) {
      const auto effective = (reflex ? drs::Setting{.value = *reflex, .inherited = false, .status = 0} : snapshot.fps);
      ImGui::BeginDisabled((!apply_reflex && (!fps_ok || state.Busy())) || state.RestoringGlobal()
          || (state.management.enabled && streamline && !state.management.manages_reflex));
      DrawCap(&state.limit, effective, apply_reflex, [&](std::optional<uint32_t> fps) {
        if (apply_reflex) {
          if (fps) {
            if (state.write_status == 0) state.write_status.reset();
            commit_reflex(*fps);
            return;
          }
          state.Start(drs::Kind::FPS_LIMIT, {}, true);
          return;
        }
        state.Start(drs::Kind::FPS_LIMIT, fps);
      });
      ImGui::EndDisabled();
    }
  }
  if (streamline && low_latency) {
    ImGui::TextWrapped("%s", Tr("NVIDIA Streamline requests V-Sync by default. When V-Sync and G-SYNC are active, Reflex automatically caps FPS just below the refresh rate (about 116 FPS at 120 Hz). This is normal; no manual frame cap is needed."));
  }
  if (state.Busy()) {
    ImGui::TextDisabled("%s", Tr("Working..."));
  } else if (state.write_status && *state.write_status != 0) {
    ImGui::TextWrapped("%s (%d)", Tr("Driver profile could not be saved."), *state.write_status);
  } else if (state.write_status == 0) {
    ImGui::TextWrapped("%s", Tr(carrier
        ? "Saved to the selected NVIDIA profile. Restart the game to use the new settings."
        : "Saved to this game’s NVIDIA driver profile. Restart the game to use the new settings."));
  }
  if (profile && !carrier && !state.Busy() && (!gsync_ok || !vsync_ok || !fps_ok)) {
    const int code = (snapshot.status != 0 ? snapshot.status : !gsync_ok ? snapshot.gsync.status
        : !vsync_ok ? snapshot.vsync.status : snapshot.fps.status);
    ImGui::TextWrapped("%s (%d)", Tr("NVIDIA driver profile unavailable."), code);
  }
  if (profile) {
    ImGui::BeginDisabled(state.Busy());
    if (ImGui::SmallButton(std::format("{}###driver_refresh", Tr("Refresh")).c_str())) {
      state.Start();
      state.write_status.reset();
      state.limit.editing = state.source_limit.editing = state.reflex_limit.editing = false;
    }
    ImGui::EndDisabled();
  }
}

}  // namespace renodx::addons::dlss5::ui::driver_settings
