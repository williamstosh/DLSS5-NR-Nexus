#include "../driver_game_settings.hpp"

#include <chrono>
#include <cstdio>
#include <cwchar>

namespace settings = renodx::addons::dlss5::driver_game_settings;

static_assert(settings::ValidValue(settings::Kind::VSYNC, settings::kVsyncApp));
static_assert(settings::ValidValue(settings::Kind::VSYNC, settings::kVsyncFast));
static_assert(!settings::ValidValue(settings::Kind::VSYNC, 1));
static_assert(settings::ValidValue(settings::Kind::FPS_LIMIT, 0));
static_assert(settings::ValidValue(settings::Kind::FPS_LIMIT, 116));
static_assert(!settings::ValidValue(settings::Kind::FPS_LIMIT, 1024));
static_assert(settings::ValidValue(settings::Kind::GSYNC, settings::kGsyncDisabled));
static_assert(settings::ValidValue(settings::Kind::GSYNC, settings::kGsyncEnabled));
static_assert(!settings::ValidValue(settings::Kind::GSYNC, 2));

namespace {

constexpr settings::MfgProfile dynamic_profile{
    .status = 0, .mode = {4, true, 0}, .fixed_count = {0, false, 0},
    .max_count = {5, true, 0}, .target = {0x01000000, false, 0}};
static_assert(dynamic_profile.Dynamic() && dynamic_profile.HasOverride());
static_assert(dynamic_profile.FixedMultiplier() == 0 && dynamic_profile.MaxMultiplier() == 6);
static_assert(dynamic_profile.AutoTarget() && dynamic_profile.TargetFps() == 0);
constexpr settings::MfgProfile fixed_profile{
    .status = 0, .mode = {0, false, 0}, .fixed_count = {1, true, 0},
    .max_count = {0, false, 0}, .target = {116, true, 0}};
static_assert(!fixed_profile.Dynamic() && fixed_profile.HasOverride());
static_assert(fixed_profile.FixedMultiplier() == 2 && fixed_profile.MaxMultiplier() == 0);
static_assert(!fixed_profile.AutoTarget() && fixed_profile.TargetFps() == 116);
constexpr settings::MfgProfile invalid_profile{
    .status = 0, .mode = {4, true, settings::internal::kSettingNotFound}, .fixed_count = {16, false, 0},
    .max_count = {0x01000000, true, 0}, .target = {0x01000001, false, 0}};
static_assert(!invalid_profile.Dynamic() && !invalid_profile.HasOverride());
static_assert(invalid_profile.MaxMultiplier() == 0 && invalid_profile.FixedMultiplier() == 0);
static_assert(!invalid_profile.AutoTarget() && invalid_profile.TargetFps() == 0);

}  // namespace

namespace renodx::addons::dlss5::driver_game_settings::internal {

struct TestAccess {
  static int32_t SeedLegacyGsyncProfile() {
    Session session;
    if (session.status != 0) return session.status;
    auto result = session.Find();
    if (result != 0) return result;
    Profile profile{};
    result = session.ProfileInfo(&profile);
    if (result != 0) return result;
    if (profile.predefined != 0 || profile.app_count != 1 || _wcsicmp(profile.name, session.path_) != 0) return -5;

    // Earlier RHI profiles contained only these three fields, without Application Mode.
    constexpr std::array legacy{GsyncField{0x1094F157, 0}, GsyncField{0x10A879AC, 1}, GsyncField{0x10A879CF, 1}};
    for (const auto& field : legacy) {
      result = session.SetRaw(field.id, field.disabled_value);
      if (result != 0) return result;
    }
    return session.Save();
  }

  static int32_t RemoveTestProfile() {
    Session session;
    if (session.status != 0) return session.status;
    auto result = session.Find();
    if (result == kNotFound) return 0;
    if (result != 0) return result;
    Profile profile{};
    result = session.ProfileInfo(&profile);
    if (result != 0) return result;
    // Delete only the synthetic profile created for this GUID-qualified executable.
    if (profile.predefined != 0 || profile.app_count != 1 || _wcsicmp(profile.name, session.path_) != 0) return -5;
    const auto remove = session.Get<int32_t(__cdecl*)(void*, void*)>(0x17093206);
    if (!remove) return -3;
    result = remove(session.session_, session.profile_);
    if (result != 0) return result;
    return session.Save();
  }
};

}  // namespace renodx::addons::dlss5::driver_game_settings::internal

namespace {

bool Match(settings::Setting setting, uint32_t value, bool inherited) {
  return setting.status == 0 && setting.value == value && setting.inherited == inherited;
}

void Print(const char* name, settings::Snapshot snapshot) {
  std::printf("%s: status=%d apps=%u vsync=(%d,0x%08x,inherited=%d) fps=(%d,%u,inherited=%d) gsync=(%d,%u,inherited=%d)\n",
              name, snapshot.status, snapshot.app_count, snapshot.vsync.status, snapshot.vsync.value,
              snapshot.vsync.inherited, snapshot.fps.status, snapshot.fps.value, snapshot.fps.inherited,
              snapshot.gsync.status, snapshot.gsync.value, snapshot.gsync.inherited);
}

bool CheckWrite(settings::Kind kind, std::optional<uint32_t> value, const char* name) {
  const auto start = std::chrono::steady_clock::now();
  const int32_t result = settings::Write(kind, value);
  const auto duration = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  std::printf("%s: write=%d %.1f ms\n", name, result, duration);
  return result == 0;
}

bool Exercise(settings::Snapshot baseline) {
  if (!CheckWrite(settings::Kind::VSYNC, settings::kVsyncOn, "force-on")) return false;
  {
    settings::internal::Session session;
    settings::internal::Application app{};
    settings::internal::Profile profile{};
    if (session.status != 0 || session.Find(&app) != 0 || session.ProfileInfo(&profile) != 0) return false;
    std::wprintf(L"DRS native profile name='%ls' application name='%ls' apps=%u\n", profile.name, app.names[0], profile.app_count);
    // Native DRS may normalize the application association to use a basename;
    // the unique executable name prevents collision with user applications.
    if (profile.app_count != 1 || profile.predefined != 0) return false;
  }
  const auto on = settings::Read();
  Print("on", on);
  if (on.app_count != 1 || !Match(on.vsync, settings::kVsyncOn, false)
      || !Match(on.fps, baseline.fps.value, true)) return false;

  const auto inherited_original = settings::ReadFpsProfile();
  const auto inherited_off = settings::WriteFpsProfile(inherited_original, 0);
  if (inherited_off.status != 0 || !Match(inherited_off.current.fps, 0, false)) return false;
  const auto inherited_back = settings::WriteFpsProfile(inherited_off.current, std::nullopt);
  std::printf("managed inherited restore=%d\n", inherited_back.status);
  if (inherited_back.status != 0 || !Match(inherited_back.current.fps, baseline.fps.value, true)) return false;

  if (!CheckWrite(settings::Kind::FPS_LIMIT, 116, "fps-116")) return false;
  const auto capped = settings::Read();
  Print("116", capped);
  if (!Match(capped.fps, 116, false) || !Match(capped.vsync, settings::kVsyncOn, false)) return false;

  const auto managed_original = settings::ReadFpsProfile();
  if (managed_original.status != 0 || !managed_original.registered || !managed_original.game_only
      || managed_original.applications.size() != 1 || !Match(managed_original.fps, 116, false)) return false;
  const auto off = settings::WriteFpsProfile(managed_original, 0);
  std::printf("managed app Off=%d identity=%d\n", off.status, settings::SameFpsProfile(managed_original, off.current));
  if (off.status != 0 || !Match(off.current.fps, 0, false)
      || settings::WriteFpsProfile(managed_original, 75).status == 0) return false;
  const auto restored_116 = settings::WriteFpsProfile(off.current, 116);
  if (restored_116.status != 0 || !Match(restored_116.current.fps, 116, false)) return false;

  if (!CheckWrite(settings::Kind::FPS_LIMIT, 116, "fps-116-reselected")
      || !Match(settings::Read().fps, 116, false)) return false;
  if (!CheckWrite(settings::Kind::FPS_LIMIT, 137, "fps-custom-137")) return false;
  const auto custom = settings::Read();
  Print("137", custom);
  if (!Match(custom.fps, 137, false) || !Match(custom.vsync, settings::kVsyncOn, false)) return false;

  if (settings::internal::TestAccess::SeedLegacyGsyncProfile() != 0) return false;
  const auto legacy = settings::Read();
  Print("gsync-legacy-three-fields", legacy);
  if (!Match(legacy.gsync, settings::kGsyncEnabled, true)) return false;

  if (!CheckWrite(settings::Kind::GSYNC, settings::kGsyncDisabled, "gsync-disabled")) return false;
  const auto disabled = settings::Read();
  Print("gsync-disabled", disabled);
  if (!Match(disabled.gsync, settings::kGsyncDisabled, false) || !Match(disabled.fps, 137, false)
      || !Match(disabled.vsync, settings::kVsyncOn, false)) return false;
  if (!CheckWrite(settings::Kind::GSYNC, settings::kGsyncEnabled, "gsync-enabled")) return false;
  const auto enabled = settings::Read();
  Print("gsync-enabled", enabled);
  if (!Match(enabled.gsync, settings::kGsyncEnabled, true) || !Match(enabled.fps, 137, false)
      || !Match(enabled.vsync, settings::kVsyncOn, false)) return false;

  if (!CheckWrite(settings::Kind::VSYNC, std::nullopt, "restore-vsync")) return false;
  const auto inherited_vsync = settings::Read();
  Print("inherited-vsync", inherited_vsync);
  if (!Match(inherited_vsync.vsync, baseline.vsync.value, true) || !Match(inherited_vsync.fps, 137, false)) return false;
  if (!CheckWrite(settings::Kind::FPS_LIMIT, std::nullopt, "restore-fps")) return false;
  if (!CheckWrite(settings::Kind::FPS_LIMIT, std::nullopt, "restore-fps-reselected")) return false;
  const auto restored = settings::Read();
  Print("restored", restored);
  return Match(restored.vsync, baseline.vsync.value, true) && Match(restored.fps, baseline.fps.value, true);
}

}  // namespace

int main(int argc, char**) {
  if (settings::Write(settings::Kind::VSYNC, 1) != -5
      || settings::Write(settings::Kind::FPS_LIMIT, 1024) != -5
      || settings::Write(settings::Kind::GSYNC, 2) != -5) return 1;
  const auto baseline = settings::Read();
  Print("baseline", baseline);
  const auto& mfg = baseline.mfg;
  std::printf("MFG status=%d dynamic=%d fixed=%u max=%u auto_target=%d fps=%u\n", mfg.status, mfg.Dynamic(),
              mfg.FixedMultiplier(), mfg.MaxMultiplier(), mfg.AutoTarget(), mfg.TargetFps());
  for (const auto field : {mfg.mode, mfg.fixed_count, mfg.max_count, mfg.target}) {
    std::printf("DRS status=%d value=0x%08x inherited=%d\n", field.status, field.value, field.inherited);
    if (baseline.status == 0 && baseline.app_count == 0 && field.status == 0 && !field.inherited) return 5;
  }
  if (baseline.status != mfg.status) return 6;
  if (argc == 1) return 0;  // Default test is read-only on all CI hosts.

  // The runner assigns a fresh GUID executable name for every native write test.
  settings::internal::Session initial;
  if (initial.status != 0 || initial.Find() != settings::internal::kNotFound
      || baseline.status != 0 || baseline.app_count != 0
      || baseline.vsync.status != 0 || baseline.fps.status != 0) return 2;

  std::array<settings::Setting, settings::internal::kGsyncFields.size()> global_gsync{};
  {
    settings::internal::Session global;
    if (global.status != 0 || global.Global() != 0) return 2;
    for (size_t i = 0; i < global_gsync.size(); ++i) {
      global_gsync[i] = global.ReadRaw(settings::internal::kGsyncFields[i].id);
    }
  }
  const bool passed = Exercise(baseline);
  const auto cleanup = settings::internal::TestAccess::RemoveTestProfile();
  settings::internal::Session final_session;
  const auto find = final_session.Find();
  const auto final = settings::Read();
  Print("final", final);
  std::printf("cleanup=%d find=%d\n", cleanup, find);
  if (cleanup != 0 || find != settings::internal::kNotFound
      || final.app_count != 0 || !Match(final.vsync, baseline.vsync.value, true)
      || !Match(final.fps, baseline.fps.value, true)) return 3;
  settings::internal::Session global;
  if (global.status != 0 || global.Global() != 0) return 3;
  for (size_t i = 0; i < global_gsync.size(); ++i) {
    const auto id = settings::internal::kGsyncFields[i].id;
    const auto setting = global.ReadRaw(id);
    const auto previous = global_gsync[i];
    std::printf("global G-SYNC field %08x before=(%d,%u,%d) after=(%d,%u,%d)\n",
                id, previous.status, previous.value, previous.inherited, setting.status, setting.value, setting.inherited);
    if (setting.status != previous.status || setting.value != previous.value || setting.inherited != previous.inherited) return 3;
  }
  return passed ? 0 : 4;
}
