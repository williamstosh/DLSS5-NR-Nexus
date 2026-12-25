/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../streamline_driver_takeover.hpp"

#include <cstdio>

namespace drs = renodx::addons::dlss5::driver_game_settings;
namespace take = renodx::addons::dlss5::streamline_driver_takeover;

int wmain(int argc, wchar_t** argv) {
  if (argc == 3 && std::wstring_view(argv[1]) == L"--confirm-restored") {
    // Exercise the actual persisted worker entry in a different Windows
    // process which has never initialized a Streamline startup snapshot.
    const std::filesystem::path path(argv[2]);
    const auto record = take::Load(path);
    if (!record || record->restored_cap != 80 || !record->restored_at
        || take::ProcessStartedAt() <= record->restored_at) return 2;
    auto current = record->original;
    current.fps = {record->restored_cap, false, 0};
    current.identity = record->managed_identity;
    bool written = false;
    const auto result = take::Update(path, take::Request{}, [&] { return current; },
        [&](const auto&, auto) -> drs::FpsWriteReceipt { written = true; return {}; });
    const auto after = take::Load(path);
    return result.restart_required || result.manages_reflex || written || !after
        || after->phase != take::Phase::EMPTY || after->restored_cap != UINT32_MAX
        || take::ShouldReadProfile(*after, take::Request{});
  }
  unsigned count = 0, failures = 0;
  const auto check = [&](bool condition, const char* label) {
    ++count;
    if (!condition) { ++failures; std::printf("FAIL %s\n", label); }
  };
  drs::FpsProfile profile{.status = 0, .fps = {116, true, 0}, .registered = true, .game_only = true,
                         .executable = L"game.exe", .name = L"game", .applications = {L"game.exe"}, .identity = L"game#1"};
  const auto original = profile;
  take::Journal journal;
  take::Request request{.route_selected = true, .active = true, .startup_cap = 116, .explicit_reflex = 90};
  unsigned writes = 0;
  bool reject_save = false, reject_write = false, prepared_before_write = false;
  uint32_t global = 116;
  const auto store = [&](const take::Journal& record) {
    if (reject_save) return false;
    journal = record;
    return true;
  };
  const auto writer = [&](const drs::FpsProfile& expected, std::optional<uint32_t> value) -> drs::FpsWriteReceipt {
    ++writes;
    if (reject_write || !drs::SameFpsProfile(expected, profile) || profile.fps != expected.fps) return {.status = -5};
    if (value && *value == 0) prepared_before_write = journal.phase == take::Phase::PREPARED;
    profile.fps = {value.value_or(global), !value.has_value(), 0};
    return {.status = 0, .current = profile};
  };
  const auto step = [&] { return take::Step(journal, profile, request, store, writer); };
  request.active = false;
  check(step().status == take::Status::WAITING && writes == 0, "no current Streamline writer, no automatic save");
  request.active = true;
  request.startup_cap = UINT32_MAX;
  check(step().status == take::Status::WAITING && writes == 0, "unknown startup limit not assumed zero");
  request.startup_cap = 116;
  profile.game_only = false;
  check(step().status == take::Status::SHARED && writes == 0, "shared profile requires explicit approval");
  profile.game_only = true;
  reject_save = true;
  check(step().status == take::Status::FAILED && writes == 0, "durable original receipt precedes DRS mutation");
  reject_save = false;
  auto result = step();
  check(result.status == take::Status::RESTART && result.restart_required && writes == 1 && prepared_before_write
        && result.driver_cap == 0 && !profile.fps.inherited && journal.original.fps == original.fps,
        "inherited driver cap migrated to explicit app Off, restart reported");
  check(result.manages_reflex && result.migrated_fps == 116 && take::EffectiveReflexFps(result.migrated_fps, 90) == 90,
        "stricter Reflex survives");
  request.active = false;
  check(step().owned && writes == 1, "normal warmup or pause does not restore");
  request.active = true; request.startup_cap = 0;
  check(step().status == take::Status::READY && !step().restart_required && writes == 1, "restart confirms Off without another write");
  global = 100;
  request.action = take::Action::DISABLE;
  result = step();
  check(result.status == take::Status::DISABLED && result.restart_required && profile.fps.inherited && profile.fps.value == 100,
        "restoring inheritance follows the current global cap");
  request.action = take::Action::TICK;
  check(step().status == take::Status::DISABLED && step().restart_required && writes == 2, "disabled persists and restart status remains");
  request.startup_cap = 100;
  check(!step().restart_required && writes == 2, "restart notice clears when current profile is effective");

  profile.fps = {116, false, 0};
  request.action = take::Action::ENABLE;
  request.startup_cap = 116;
  check(step().owned && profile.fps.value == 0 && journal.original.fps.value == 116, "re-enable captures current explicit original");
  request.action = take::Action::TICK;
  request.route_selected = false;
  check(step().status == take::Status::WAITING && profile.fps == drs::Setting{116, false, 0},
        "explicitly leaving Streamline restores the independent cap");
  request.route_selected = true; request.active = true;
  check(step().owned, "enter valid Streamline again");
  profile.fps = {75, false, 0};
  const auto before = writes;
  check(step().status == take::Status::CONFLICT && writes == before, "external cap change is not overwritten");
  request.action = take::Action::DISABLE;
  check(step().status == take::Status::DISABLED && writes == before, "disable after external edit preserves external ownership");

  request.action = take::Action::ENABLE;
  profile.fps = {15, false, 0};
  check(step().status == take::Status::UNSUPPORTED_CAP && writes == before, "unsupported low cap retained instead of silently widened");
  profile.fps = {0, true, 0};
  request.startup_cap = 0;
  check(step().status == take::Status::READY && writes == before, "already Off does not write an application override");
  request.action = take::Action::TICK;
  profile.fps = {116, true, 0};
  check(step().status == take::Status::CONFLICT && writes == before, "later global change requires explicit retake");
  request.action = take::Action::ENABLE;
  request.startup_cap = 116;
  reject_write = true;
  check(step().status == take::Status::FAILED && journal.phase == take::Phase::PREPARED
        && profile.fps.value == 116, "driver save failure preserves original and durable recovery record");
  reject_write = false;
  request.action = take::Action::TICK;
  check(step().status == take::Status::FAILED, "failed mutating transaction does not retry on each poll");
  request.action = take::Action::ENABLE;
  check(step().owned, "explicit retry can take unchanged profile");
  request.startup_cap = 0;
  request.action = take::Action::EDIT_REFLEX;
  check(step().migrated_fps == 0, "explicit cap edit relinquishes automatic migrated cap");
  request.action = take::Action::TICK;
  request.reflex_refused = true;
  check(step().status == take::Status::READY && profile.fps.value == 0, "a later explicit Reflex edit does not reintroduce the original cap");
  journal.migrated_fps = 75;  // An automatically migrated value fails in a later game launch.
  check(step().status == take::Status::REFLEX_FAILED && profile.fps.inherited,
        "driver cap restored if actual Reflex request is refused");
  const auto refusal_writes = writes;
  check(step().status == take::Status::REFLEX_FAILED && writes == refusal_writes, "Reflex refusal persists without retake");

  // Only the exact reviewed profile can be approved, even if it changed
  // between drawing the confirmation and starting the DRS worker.
  request.reflex_refused = false;
  profile.game_only = false;
  profile.fps = {90, false, 0};
  request.startup_cap = 90;
  request.action = take::Action::APPROVE_SHARED;
  request.approved_identity = L"other";
  check(step().status == take::Status::SHARED && writes == refusal_writes, "stale shared-profile confirmation refused");
  request.approved_identity = profile.identity;
  check(step().owned && writes == refusal_writes + 1, "same reviewed shared profile may be managed");
  request.action = take::Action::TICK;
  profile.identity = L"game#2";
  check(step().status == take::Status::CONFLICT && writes == refusal_writes + 1,
        "changed association identity relinquishes even if value stays Off");
  request.action = take::Action::ENABLE;
  profile.game_only = true;
  profile.fps = {90, false, 0};
  check(step().owned, "retake current game-only profile");
  const auto release_writes = writes;
  request.action = take::Action::RELEASE;
  check(step().status == take::Status::DISABLED && profile.fps.value == 0 && writes == release_writes,
        "explicit handoff retains the same Off setting without restoring");
  request.action = take::Action::ENABLE;
  profile.status = -3;
  check(step().status == take::Status::FAILED && writes == release_writes,
        "unavailable DRS does not claim effective Off");
  profile.status = 0;

  // The saved driver profile changes immediately but the process's actual
  // driver limit remains latched. Exercise the production interval selection.
  namespace rate = renodx::addons::dlss5::temporal_backend::dlss_mfg;
  const auto interval = [&](const take::Result& feedback, bool driver = false, uint32_t configured = 0) {
    return take::RequestedReflexLimit(driver, configured, feedback.manages_reflex, feedback.migrated_fps,
                                      request.startup_cap, feedback.driver_cap);
  };
  journal = {};
  profile = original;
  profile.fps = {80, false, 0};
  request = {.route_selected = true, .active = true, .owns_output = true, .startup_cap = 80};
  check(step().owned && profile.fps.value == 0, "80 FPS explicit driver cap migrated");
  request.startup_cap = 0;
  check(interval(step()) == 12500, "current Streamline applies the migrated 80 FPS interval after restart");
  request.route_selected = false;
  const auto exit_writes = writes;
  result = step();
  check(journal.phase == take::Phase::RESTORED && result.restart_required && result.restoring
      && profile.fps.value == 80 && writes == exit_writes + 1 && interval(result) == 12500,
      "route change saves 80 but still limits actual old Streamline output before restart");
  check(interval(result, false, 60) == 16667 && interval(result, true, 0) == 12500
      && rate::AdditionalLimit(16667, interval(result)) == std::nullopt
      && rate::AdditionalLimit(0, interval(result)) == 12500,
      "existing user/game limit remains stricter through Reflex SetOptions, regardless of mode");
  request.active = false;
  check(take::ShouldReadProfile(journal, request) && step().restart_required && interval(step()) == 12500
      && writes == exit_writes + 1, "subsequent background poll and old owner pause retain both cap and restart");
  request.owns_output = false;
  result = step();
  check(take::ShouldReadProfile(journal, request) && result.restart_required && result.restore_reflex_unavailable
      && !result.manages_reflex && !interval(result),
      "actual owner retired: restart notice remains, no independent limiter is invented");
  request.startup_cap = 80;
  result = step();
  check(!result.restart_required && journal.phase == take::Phase::EMPTY && !take::ShouldReadProfile(journal, request),
      "startup cap confirmed: completed automatic restoration stops background polling");

  profile.fps = {80, false, 0};
  request = {.route_selected = true, .active = true, .owns_output = true, .startup_cap = 80};
  check(step().owned, "reenter Streamline after restoration");
  request.startup_cap = 0;
  request.action = take::Action::DISABLE;
  result = step();
  check(result.status == take::Status::DISABLED && !result.enabled && result.restoring && result.restart_required
      && profile.fps.value == 80 && interval(result) == 12500,
      "stop and restore leaves the actual running writer capped at 80 until restart");
  request.action = take::Action::TICK;
  profile.status = -3;
  result = step();
  check(result.status == take::Status::FAILED && result.restart_required && interval(result) == 12500
      && result.driver_cap == UINT32_MAX, "temporary DRS read failure retains confirmed transition, not fake saved value");
  profile.status = 0;
  request.reflex_refused = true;
  result = step();
  check(result.restore_reflex_unavailable && result.restart_required && interval(result) == 12500,
      "Reflex refusal remains visible while the existing owner retains the requested limit");
  request.reflex_refused = false;
  profile.fps = {60, false, 0};
  result = step();
  check(result.restart_required && interval(result) == 16667 && !result.enabled,
      "external stricter restored profile change is not written over");
  const auto disabled_writes = writes;
  request.startup_cap = 60;
  result = step();
  check(!result.restart_required && !result.manages_reflex && writes == disabled_writes,
      "after restarting disabled ownership stays disabled and no extra limit is added");

  // Persist and reload an unfinished restore exactly as the background worker does.
  journal = {};
  profile.fps = {80, false, 0};
  request = {.route_selected = true, .active = true, .owns_output = true, .startup_cap = 80};
  check(step().owned, "prepare durable restored state");
  request.startup_cap = 0;
  request.route_selected = false;
  check(step().restoring && journal.phase == take::Phase::RESTORED, "durable pending restoration established");
  const auto journal_file = std::filesystem::current_path() / L"limiter-test.state";
  check(take::Save(journal_file, journal), "durable receipt saved");
  const auto read = take::Load(journal_file);
  check(read && read->phase == journal.phase && read->original.fps == journal.original.fps
        && read->original.identity == journal.original.identity && read->managed_identity == journal.managed_identity
        && read->restored_cap == 80 && read->migrated_fps == 80 && read->restored_at == journal.restored_at
        && read->restored_at >= take::ProcessStartedAt(),
        "journal round-trips profile, original state and pending restore cap");
  if (read) {
    journal = *read;
    request.active = false;
    request.owns_output = false;
    check(step().restart_required && take::ShouldReadProfile(journal, request),
          "reloaded completed DRS save keeps restart notice when no writer is present");
    request.startup_cap = UINT32_MAX;
    const auto no_write = [](const auto&, auto) -> drs::FpsWriteReceipt { return {.status = -88}; };
    check(take::Update(journal_file, request, [&] { return profile; }, no_write).restart_required,
          "same-process background read cannot mistake a restored save for the running startup cap");
    auto changed = profile;
    changed.fps = {60, false, 0};
    check(!take::PriorRestoreConfirmed(journal, changed, journal.restored_at + 1)
        && !take::PriorRestoreConfirmed(journal, profile, journal.restored_at),
          "unconfirmed changed values or same-time processes cannot confirm startup");
    changed.status = -3;
    check(!take::PriorRestoreConfirmed(journal, changed, journal.restored_at + 1),
          "failed profile read is not a startup confirmation");

    // Use the real creation time of a new Windows process, not an assigned
    // request.startup_cap, to confirm the persisted restoration on a non-SL launch.
    wchar_t exe[32768]{};
    const auto length = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    STARTUPINFOW startup{.cb = sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION child{};
    auto command = std::wstring(L"\"") + exe + L"\" --confirm-restored \"" + journal_file.native() + L"\"";
    const bool created = length && length < std::size(exe)
        && CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child);
    DWORD exit_code = 2;
    if (created) {
      const auto wait = WaitForSingleObject(child.hProcess, 10000);
      if (wait == WAIT_OBJECT_0) GetExitCodeProcess(child.hProcess, &exit_code);
      else TerminateProcess(child.hProcess, 2);
      CloseHandle(child.hThread);
      CloseHandle(child.hProcess);
    }
    const auto after = take::Load(journal_file);
    check(created && exit_code == 0 && after && after->phase == take::Phase::EMPTY
        && !take::ShouldReadProfile(*after, take::Request{}),
          "new non-Streamline process confirms prior restoration via worker without DRS writes or repeat polls");
  }
  std::error_code ec;
  std::filesystem::remove(journal_file, ec);
  std::printf("checks=%u failures=%u\n", count, failures);
  return failures != 0;
}
