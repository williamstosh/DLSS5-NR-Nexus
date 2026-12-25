/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../streamline_driver_takeover.hpp"

#include <cstdio>

namespace drs = renodx::addons::dlss5::driver_game_settings;
namespace take = renodx::addons::dlss5::streamline_driver_takeover;

int main() {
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

  const auto journal_file = std::filesystem::current_path() / L"limiter-test.state";
  check(take::Save(journal_file, journal), "durable receipt saved");
  const auto read = take::Load(journal_file);
  check(read && read->phase == journal.phase && read->original.fps == journal.original.fps
        && read->original.identity == journal.original.identity && read->managed_identity == journal.managed_identity,
        "journal round-trips profile and original state");
  std::error_code ec;
  std::filesystem::remove(journal_file, ec);
  std::printf("checks=%u failures=%u\n", count, failures);
  return failures != 0;
}
