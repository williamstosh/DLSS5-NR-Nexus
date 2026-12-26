/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// CPU only. No DRS session, driver edit, helper process or GUI.
#include <cstdio>
#include <cwchar>

#include "../../driver_game_settings.hpp"

int main() {
  using namespace renodx::addons::dlss5::driver_game_settings;
  constexpr auto game = L"D:/Game/source_app.exe";
  constexpr auto carrier = L"D:/Game/NR-Nexus-Carrier/nexus-carrier.exe";
  if (!internal::LocalCarrier(game, carrier) || internal::LocalCarrier(game, L"D:/Shared/NR-Nexus-Carrier/nexus-carrier.exe")
      || internal::LocalImage(L"source_app.exe") || internal::LocalImage(L"D:/Game/../source_app.exe")) return 1;
  internal::Application app{};
  wcscpy_s(app.names[0], L"d:\\GAME\\source_app.exe");
  if (!internal::DedicatedApplication(app, game)) return 2;
  app.predefined = 1;
  if (internal::DedicatedApplication(app, game)) return 3;
  app.predefined = 0;
  app.flags = 2;
  if (internal::DedicatedApplication(app, game)) return 3;
  app.flags = 0;
  for (auto* condition : {app.names[2], app.names[3], app.command_line}) {
    condition[0] = L'x';
    if (internal::DedicatedApplication(app, game)) return 4;
    condition[0] = 0;
  }
  for (const auto* other : {L"source_app.exe", L"D:/Other/source_app.exe", L"D:/Game/source*.exe"}) {
    wcscpy_s(app.names[0], other);
    if (internal::DedicatedApplication(app, game)) return 5;
  }
  Snapshot baseline{.status = 0, .vsync = {kVsyncOn, true, 0}, .fps = {0, true, 0}, .global_fps = {0, true, 0},
      .source_pid = 11, .source_status = 0, .source_fps = {0, true, 0}, .source_vsync = {kVsyncOn, true, 0},
      .source_profile = {.access = Access::CREATABLE, .pid = 11, .generation = 1, .creation = 22, .window = 33, .executable = game},
      .output_profile = {.access = Access::DEDICATED, .pid = 44, .generation = 1, .creation = 55, .window = 66,
                         .executable = carrier, .identity = L"Private"}};
  const internal::EndpointEdit source{Endpoint::SOURCE, baseline, Kind::VSYNC, kVsyncOff};
  const internal::EndpointEdit output{Endpoint::OUTPUT, baseline, Kind::FPS_LIMIT, 116};
  if (!source.Valid() || !output.Valid() || !source.Matches(baseline, false, false)
      || source.Matches(baseline, true, false) || !output.Matches(baseline, false, false)) return 6;
  auto next = baseline;
  next.source_profile.access = Access::DEDICATED;
  next.source_profile.identity = game;
  if (!source.Matches(next, true, false)) return 7;
  next.source_vsync = {kVsyncOff, false, 0};
  if (!source.Matches(next, true, true) || output.Matches(next, true, true)) return 8;
  next.source_profile.identity = L"source_app.exe";
  if (source.Matches(next, true, true)) return 9;
  next = baseline;
  next.fps = {116, false, 0};
  if (!output.Matches(next, true, true)) return 10;
  const internal::EndpointEdit restore{Endpoint::OUTPUT, next, Kind::FPS_LIMIT, std::nullopt};
  if (!restore.Matches(baseline, true, true) || restore.Matches(next, true, true)) return 11;
  for (unsigned i = 0; i != 13; ++i) {
    auto stale = next;
    switch (i) {
      case 0: ++stale.source_profile.generation; break;
      case 1: ++stale.output_profile.creation; break;
      case 2: ++stale.output_profile.window; break;
      case 3: ++stale.output_profile.pid; break;
      case 4: stale.output_profile.access = Access::SHARED; break;
      case 5: stale.output_profile.executable = L"D:/Shared/nexus-carrier.exe"; break;
      case 6: stale.source_fps = stale.fps; break;
      case 7: stale.global_fps = stale.fps; break;
      case 8: stale.fps.inherited = true; break;
      case 9: stale.output_profile.identity = L"Other"; break;
      case 10: stale.source_profile.access = Access::UNAVAILABLE; break;
      case 11: stale.source_status = -1; break;
      case 12: stale.source_profile.vrr_mode = {0, false, 0}; break;
    }
    if (output.Matches(stale, true, true)) return 12;
  }
  if (internal::EndpointEdit{Endpoint::SOURCE, baseline, Kind::GSYNC, 0}.Valid()
      || internal::EndpointEdit{Endpoint::OUTPUT, baseline, Kind::VSYNC, 1}.Valid()
      || Editable(Access::SHARED) || Editable(Access::UNAVAILABLE)) return 13;
  const internal::EndpointEdit cap{Endpoint::SOURCE, baseline, Kind::FPS_LIMIT, 0};
  auto off = baseline;
  off.source_profile.access = Access::DEDICATED;
  off.source_profile.identity = game;
  if (cap.Matches(off, true, true)) return 14;  // An inherited zero is not a saved override.
  off.source_fps = {0, false, 0};
  if (!cap.Matches(off, true, true) || cap.Matches(off, false, false)) return 15;
  const internal::EndpointEdit clear{Endpoint::SOURCE, off, Kind::FPS_LIMIT, std::nullopt};
  auto missing = off;
  missing.source_fps = {.status = internal::kSettingNotFound};
  if (!clear.Matches(missing, true, true) || clear.Matches(off, true, true)) return 16;
  std::puts("PASS case=driver-endpoints evidence=CPU+MOCK writes=0");
}
