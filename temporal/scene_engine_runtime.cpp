/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live.cpp, Copyright (c) 2026 Michael Robles.
// See third_party/mfg-unlocker/LICENSE.
#include "scene_engine_runtime.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <numbers>

#include "../fg_frame.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/unity_screen.h"
#if defined(_WIN64)
#include "../third_party/mfg-unlocker/source/native/scene_feed/creation_policy.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/creation_screen.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/dunia_policy.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/dunia_screen.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/fromsoft_policy.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/fromsoft_screen.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/respawn_screen.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/ue3_screen.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/unreal_cvars.h"
#endif

namespace renodx::addons::dlss5::scene_feed::engine {
namespace {

namespace policy = ::scene_feed::live_policy;
namespace unity = ::scene_feed::unity_screen;
#if defined(_WIN64)
namespace creation = ::scene_feed::creation_screen;
namespace dunia = ::scene_feed::dunia_screen;
namespace fromsoft = ::scene_feed::fromsoft_screen;
namespace respawn = ::scene_feed::respawn_screen;
namespace ue3 = ::scene_feed::ue3_screen;
namespace unreal = ::scene_feed::unreal_cvars;
#endif

// The upstream controllers address one main camera / graphics setting in
// the process. Scope the lease to its real output and give it back even
// when the last consumer stops before the next Present.
void OnUnitySceneEvent() noexcept;

struct Control {
  ScreenFrame frame;
  ScreenState state;
  bool camera_asked = false, own_size = false;
  uint64_t camera_ms = 0;
  policy::PresentPace pace;
  internal::SceneEvent event;
  internal::UnityScale camera_scale;
  bool unity_size = false, undo_unity = false;
  uint32_t missed_size = 0;
  uint32_t original_width = 0, original_height = 0;
  policy::ResolutionInputs resolution;
#if defined(_WIN64)
  internal::UnrealRatio unreal_scale;
  internal::UnrealOutput unreal_output;
  policy::ScaleWhileTaken direct;
  ::scene_feed::dunia_policy::ScaleLatch stretch;
  bool ue3_size = false;
#endif

  // The active source may now be the size we asked for. It is still
  // owned by this request, not an independent game override.
  bool AtAskedSize() const noexcept {
    return resolution.asks && frame.width == resolution.askedWidth && frame.height == resolution.askedHeight;
  }

  policy::ResolutionStep SourceStep(float scale) noexcept {
    auto& in = resolution;
    in.windowWidth = frame.output_width;
    in.windowHeight = frame.output_height;
    in.gameWidth = frame.width;
    in.gameHeight = frame.height;
    in.engine = in.atWindow = in.bridged = in.dlss = true;
    in.scale = scale;
    in.mode = policy::DlssModeForScale(scale);
    state.scaled = AtAskedSize();
    in.reached |= state.scaled;
    const auto step = policy::PlanResolution(in);
    in.listed = nullptr;
    in.listedCount = 0;
    return step;
  }

  // As in ResolutionLocked, a refused ask also counts. Do not send a
  // failing window-thread request every Present.
  void SourceAttempt(uint32_t width, uint32_t height, policy::DlssMode mode) noexcept {
    auto& in = resolution;
    if (!in.asks) {
      original_width = frame.width;
      original_height = frame.height;
    }
    if (in.askedWidth != width || in.askedHeight != height) in.asks = 0;
    ++in.asks;
    in.askedWidth = width;
    in.askedHeight = height;
    in.askedMode = mode;
    in.reached = false;
  }

  bool UnityResolution(float scale, uint32_t& width, uint32_t& height) noexcept {
    width = height = 0;
    if (!frame.independent || !frame.sr || !scale || unity::Busy()) return false;
    const auto last = unity::Last();
    if (last.urp.identified) return false;
    // Unity can keep a full-size borderless chain and internally stretch a
    // smaller scene. Give the game its previous size back if that picture
    // never reaches this SR input. The upstream "asked" state prevents a
    // second trial until the requested mode or output changes.
    if (unity_size && AtAskedSize() && frame.delivered) missed_size = 0;
    else if (unity_size && ++missed_size >= policy::ScaleRecovery::kMissingFrames && UnityRestore(width, height)) {
      undo_unity = true;
      return true;
    }
    if (!frame.delivered && !frame.StartSourceScale()) return false;
    const auto step = SourceStep(scale);
    if (!step.ask) return false;
    SourceAttempt(step.width, step.height, step.mode);
    width = step.width;
    height = step.height;
    return true;
  }

  void UnityAsked(uint32_t width, uint32_t height) noexcept {
    missed_size = 0;
    if (std::exchange(undo_unity, false)) {
      resolution.reached = false;
      unity_size = state.scaled = false;
      return;
    }
    unity_size = width == resolution.askedWidth && height == resolution.askedHeight;
  }

  bool UnityRestore(uint32_t& width, uint32_t& height) const noexcept {
    width = height = 0;
    if (!unity_size) return false;
    const auto last = unity::Last();
    const bool unchanged = frame.width == original_width && frame.height == original_height;
    const bool applied = last.width == resolution.askedWidth && last.height == resolution.askedHeight && !*last.why;
    if (!AtAskedSize() && !(unchanged && applied)) return false;
    width = applied && last.beforeWidth > 0 ? static_cast<uint32_t>(last.beforeWidth) : original_width;
    height = applied && last.beforeHeight > 0 ? static_cast<uint32_t>(last.beforeHeight) : original_height;
    return true;
  }

  void Restore() noexcept {
    if (frame.engine == Id::UNITY) {
      unity::SetSceneDone(nullptr);
      unity::WantVectors(false);
      const bool restore = unity::WantUrp({});
      uint32_t width = 0, height = 0;
      if (UnityRestore(width, height) || event.input.asked) unity::Ask(frame.window, width, height, false);
      else if ((restore || camera_asked) && !unity::Busy()) unity::AskCamera(frame.window);
    }
#if defined(_WIN64)
    if (frame.independent) {
      if (frame.engine == Id::FROM_SOFTWARE) fromsoft::GiveBack(frame.width, frame.height);
      if (ue3_size && frame.width == resolution.askedWidth && frame.height == resolution.askedHeight) {
        ue3::Ask(frame.window, original_width, original_height);
      }
    } else if (frame.engine == Id::UNREAL) {
      unreal::Want(false, 100.f);
    } else if (frame.family == Family::eCreation) {
      creation::BlurFirst(false);
      creation::Want(0.f);
    } else if (frame.family == Family::eDunia) {
      dunia::Want(0.f, frame.window);
    } else if (frame.family == Family::eRespawn) {
      respawn::Want(0.f);
    }
#endif
    *this = {};
  }

  void Unity(float scale) noexcept {
    // Same pace and refresh intervals as UnityCameraLocked. A load hitch
    // holds the camera request only, never an already available texture.
    const uint64_t now = GetTickCount64();
    pace.Present(now);
    unity::WantVectors(frame.NeedsUnityVectors());
    const auto last = unity::Last();
    state.orthographic = last.lensKnown && last.orthographic;
    state.vertical_focal = last.lensKnown && !last.orthographic && last.fovDegrees >= 5.f && last.fovDegrees <= 170.f
        ? 1.f / std::tan(last.fovDegrees * std::numbers::pi_v<float> / 360.f) : 0.f;
    const auto& checked = last.urp.checked;
    const bool verified = last.urp.ready && checked.width == frame.output_width && checked.height == frame.output_height;
    const float camera = camera_scale.Update(frame, scale, last.urp.identified, checked.scale, verified,
                                              last.scriptable || !last.event);
    const unity::UrpTarget target{.width = frame.output_width, .height = frame.output_height,
        .scale = camera, .nativeCanvas = camera > 0.f, .urpOnly = true};
    const bool reconcile = unity::WantUrp(target);
    state.scaled = last.urp.owned && verified;
    state.urp = last.urp.identified;
    state.draw_width = camera_scale.draw_width;
    state.draw_height = camera_scale.draw_height;
    const bool changed = frame.NeedsUnityVectors() != camera_asked;
    const bool want_scene = frame.scene && !frame.d3d12 && !last.scriptable;
    state.scene = want_scene && last.event;
    unity::SetSceneDone(want_scene ? &OnUnitySceneEvent : nullptr);
    const auto steady = pace.SteadyMs(now);
    const auto action = event.Plan(want_scene, unity::Busy(), now, steady, unity::Events());
    if (event.input.busy || (steady < policy::kUnitySteadyMs && action != policy::SceneEventStep::eOff)) return;
    uint32_t width = 0, height = 0;
    const bool resize = steady >= policy::kUnitySteadyMs && UnityResolution(scale, width, height);
    if (resize || action != policy::SceneEventStep::eNothing) {
      if (!unity::Ask(frame.window, width, height, want_scene)) return;
      if (resize) UnityAsked(width, height);
      event.Asked(want_scene);
    } else {
      if (!reconcile && !changed && camera_ms && now - camera_ms < (last.vectors && last.lensKnown ? 5000u : 2000u)) return;
      if (!unity::AskCamera(frame.window)) return;
    }
    camera_ms = now;
    camera_asked = frame.NeedsUnityVectors();
  }

#if defined(_WIN64)
  void ResizeSource(float scale) noexcept {
    const char* why = "";
    const bool cs = frame.engine == Id::FROM_SOFTWARE;
    const bool same = resolution.scale == scale && frame.output_width == resolution.windowWidth
        && frame.output_height == resolution.windowHeight;
    if (!frame.delivered && ((same && AtAskedSize()) || !frame.StartSourceScale())) {
      if (!AtAskedSize() || ++missed_size < policy::kRelearnHoldFrames) return;
      // No upscale on the requested size. Keep PlanResolution's "asked"
      // state across the return, so the same setting does not loop.
      if (cs) fromsoft::GiveBack(frame.width, frame.height);
      else if (ue3_size && !ue3::Ask(frame.window, original_width, original_height)) return;
      ue3_size = resolution.reached = state.scaled = false;
      missed_size = 0;
      return;
    }
    missed_size = 0;
    constexpr auto CAPACITY = ::scene_feed::fromsoft_policy::kMaxListSizes;
    uint32_t listed[2 * CAPACITY]{};
    auto& in = resolution;
    if (cs) {
      if (!fromsoft::Detect()) return;
      fromsoft::SetWindow(frame.window, false);
      if (!fromsoft::Askable(frame.width, frame.height, why)) return;
      if (fromsoft::TakeReturned()) in.asks = 0;
      in.listedCount = fromsoft::ListedSizes(listed, CAPACITY);
      in.listed = in.listedCount ? listed : nullptr;
    } else {
      if (!ue3::Detect() || !ue3::Askable(frame.window, why)) return;
      in.busy = ue3::Busy();
    }
    const auto step = SourceStep(scale);
    if (!step.ask) return;
    SourceAttempt(step.width, step.height, step.mode);
    if (cs) {
      if (!fromsoft::Ask(frame.width, frame.height, step.width, step.height, why)) return;
    } else {
      if (!ue3::Ask(frame.window, step.width, step.height)) return;
      ue3_size = true;
    }
  }

  void Internal(float scale) noexcept {
    state.preparing = false;
    const bool scene = frame.width && frame.height;
    const bool asked = frame.sr && scale > 0.f && scale < 1.f;
    if (frame.engine == Id::UNREAL) {
      if ((asked && (scene || frame.delivered)) || frame.taa_at_scene_size) unreal::Find();
      const auto current = unreal::Snapshot();
      if (!current.found) return;
      const bool fits = policy::ScreenPercentageFits(current.screenPercentage, frame.width, frame.output_width)
          || (current.exact && current.screenPercentage <= 0.f && scene);
      // A percentage already supplied by the player, including a native
      // 100%, is authoritative in automatic mode. Engine defaults (<= 0)
      // leave the preset free to make a recommendation.
      if (frame.automatic && !current.on && current.screenPercentage > 0.f) own_size = true;
      const bool upsample = unreal_output.Update(frame, current.screenPercentage);
      const bool on = unreal_scale.Update(frame, asked && !own_size, fits);
      unreal::Want(on || upsample, on ? scale * 100.f : upsample ? unreal::kGamesOwn : 100.f);
      state.scaled = on && unreal::Snapshot().on;
    } else if (frame.family == Family::eCreation) {
      creation::Start();
      if (!creation::Found()) return;
      const auto part = asked ? ::scene_feed::creation_policy::PartScale(scale, frame.output_width, frame.output_height) : 0.;
      const bool active = asked && part > 0.;
      const bool on = creation::FillsScreen()
          ? internal::UpdateScale(stretch, frame, active, scene, state.preparing)
          : internal::UpdateScale(direct, frame, active, frame.delivered, state.preparing);
      creation::BlurFirst(frame.sr && frame.delivered);
      creation::Want(on ? static_cast<float>(part) : 0.f);
      state.scaled = on;
    } else if (frame.family == Family::eDunia) {
      if (asked) dunia::Start();
      const bool on = internal::UpdateScale(stretch, frame, asked && dunia::Found(), scene, state.preparing);
      dunia::Want(on ? scale : 0.f, frame.window);
      state.scaled = dunia::Applied() > 0.f;
    } else if (frame.family == Family::eRespawn) {
      if (asked) respawn::Start();
      const bool on = internal::UpdateScale(stretch, frame, asked && respawn::Found(), scene, state.preparing);
      respawn::Want(on ? scale : 0.f);
      state.scaled = respawn::Applied() > 0.f;
    }
  }
#endif
};

std::mutex control_mutex;
Control control;

// MFG Unlocker live.cpp, OnUnitySceneEvent. The pinned runtime owns
// the callback. Never hold the engine lease across immediate-context work.
void OnUnitySceneEvent() noexcept {
  ScreenFrame current;
  {
    std::lock_guard lock(control_mutex);
    if (!control.state.scene) return;
    current = control.frame;
  }
  if (current.scene) current.scene(current.owner, current.sequence);
}

bool Update(const ScreenFrame& input, ScreenState* applied) noexcept {
  auto frame = input;
  std::lock_guard lock(control_mutex);
  if (control.frame.owner && frame.owner != control.frame.owner) {
    if (!control.frame.independent || !frame.independent) return false;
    // The source's selected output has changed during a resize.
    control.Restore();
  }
  if (control.frame.owner && frame.independent && frame.window == control.frame.window) {
    // ResizeBuffers can be the last source event before a hot disable.
    control.frame.width = frame.width;
    control.frame.height = frame.height;
  }
#if defined(_WIN64)
  // Upstream identifies UE3 and CS by the engine itself. Some UE3 games
  // advertise no Unreal version or engine token at all.
  if (frame.independent && frame.sr && frame.ratio && frame.engine == Id::UNKNOWN) {
    if (control.frame.owner && (control.frame.engine == Id::FROM_SOFTWARE || control.frame.engine == Id::UNREAL)) {
      frame.engine = control.frame.engine;
      frame.family = control.frame.family;
    } else if (frame.StartSourceScale() || (frame.delivered && !(frame.automatic && frame.GameScale()))) {
      if (fromsoft::Detect()) frame.engine = Id::FROM_SOFTWARE;
      else if (fg::PinRuntimeCallback() && ue3::Detect()) {
        frame.engine = Id::UNREAL;
        frame.family = Family::eUnreal;
      }
    }
  }
#endif
  const bool unity_game = frame.engine == Id::UNITY;
  bool wanted = unity_game && (frame.vectors || frame.sr || frame.scene);
#if defined(_WIN64)
  if (frame.independent) {
    wanted |= frame.sr && frame.ratio && (frame.engine == Id::FROM_SOFTWARE
        || (frame.engine == Id::UNREAL && (frame.family == Family::eUnreal || frame.family == Family::eNone)));
  } else {
    wanted |= (frame.family == Family::eCreation && frame.vectors)
        || (frame.sr && (frame.engine == Id::UNREAL || frame.family == Family::eDunia
                        || frame.family == Family::eRespawn || frame.family == Family::eCreation));
  }
#endif
  if (control.frame.owner && (!wanted || frame.window != control.frame.window || frame.engine != control.frame.engine
      || frame.family != control.frame.family || frame.independent != control.frame.independent
      || (control.frame.sr && (!frame.sr || frame.automatic != control.frame.automatic)))) control.Restore();
  if (!wanted || !frame.owner || !frame.window || !frame.sequence) return false;
  if (frame.sequence == control.frame.sequence) {
    // An earlier screen receipt and a later missing-field report can
    // concern the same base. Merge the new demand without advancing pace.
    if (unity_game && frame.NeedsUnityVectors() && !control.frame.NeedsUnityVectors()) {
      control.frame.vectors = true;
      unity::WantVectors(true);
      if (!unity::Busy() && control.pace.SteadyMs(GetTickCount64()) >= policy::kUnitySteadyMs
          && unity::AskCamera(frame.window)) control.camera_asked = true;
    }
    if (applied) *applied = control.state;
    return true;
  }
  if (!control.frame.owner && !fg::PinRuntimeCallback()) return false;
  control.frame = frame;
  control.state.family = frame.family;
  if (!frame.automatic || !frame.sr) control.own_size = false;
  else if (frame.GameScale() && (frame.independent ? !control.AtAskedSize() : !control.state.scaled)) {
    // Unity reports a successful camera change on its own thread. The
    // first smaller frame may precede our next poll of the URP status.
    if (!unity_game || !unity::Last().urp.owned) control.own_size = true;
  }
  const float scale = control.own_size ? 0.f : static_cast<float>(frame.ratio) / 10000.f;
  if (unity_game) {
    control.Unity(scale);
  }
#if defined(_WIN64)
  else if (frame.independent) {
    if (scale > 0.f) control.ResizeSource(scale);
  } else {
    control.Internal(scale);
  }
#endif
  if (applied) *applied = control.state;
  return true;
}

void Stop(uintptr_t owner) noexcept {
  std::lock_guard lock(control_mutex);
  if (control.frame.owner && (!owner || control.frame.owner == owner)) control.Restore();
}

ScreenState Inspect(HWND window) noexcept {
  std::lock_guard lock(control_mutex);
  return control.frame.window == window ? control.state : ScreenState{};
}

struct RegisterDriver {
  RegisterDriver() noexcept {
    driver.present = &Update;
    driver.release = &Stop;
    driver.applied = &Inspect;
#if defined(_WIN64)
    driver.offset = +[](uint32_t width, uint32_t height, float& x, float& y) noexcept {
      // A Bridge can observe the engine's existing offset without asking
      // the game to change its scale.
      creation::Start();
      return creation::Offset(width, height, x, y);
    };
#endif
  }
} registration;

}  // namespace
}  // namespace renodx::addons::dlss5::scene_feed::engine
