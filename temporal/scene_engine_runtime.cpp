/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live.cpp, Copyright (c) 2026 Michael Robles.
// See third_party/mfg-unlocker/LICENSE.
#include "scene_engine_runtime.hpp"
#include "scene_unity_input.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <numbers>

#include "../fg_frame.hpp"
#include "../sr/render_size.hpp"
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
  internal::SourceSize source;
  uint32_t missed_size = 0;
  policy::ResolutionInputs resolution;
  policy::SizeNotice unity_size_notice;
#if defined(_WIN64)
  internal::UnrealRatio unreal_scale;
  internal::UnrealOutput unreal_output;
  policy::ScaleWhileTaken direct;
  ::scene_feed::dunia_policy::ScaleLatch stretch;
#endif

  // The active source may now be the size we asked for. It is still
  // owned by this request, not an independent game override.
  bool AtAskedSize() const noexcept {
    return resolution.asks && ((frame.width == resolution.askedWidth && frame.height == resolution.askedHeight)
        || (frame.engine == Id::UNITY && source.Current(frame)));
  }

  policy::ResolutionStep SourceStep(float scale) noexcept {
    auto& in = resolution;
    const bool same_request = in.scale == scale && in.windowWidth == frame.output_width && in.windowHeight == frame.output_height;
    const uint32_t observed[]{source.applied.width, source.applied.height};
    if (frame.engine == Id::UNITY && same_request && source.Current(frame)) {
      // PlanResolution accepts an actual supported extent instead of asking
      // for the mode's ideal integer dimensions again.
      in.listed = observed;
      in.listedCount = 1;
    }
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
    if (in.askedWidth != width || in.askedHeight != height) in.asks = 0;
    ++in.asks;
    in.askedWidth = width;
    in.askedHeight = height;
    in.askedMode = mode;
    in.reached = false;
  }

  bool UnityResolution(float scale, const unity::Outcome& last, uint32_t& width, uint32_t& height,
                       bool& undo) noexcept {
    width = height = 0;
    if (!frame.independent || !frame.sr || !scale || last.urp.identified || unity::Busy()) return false;
    // Screen.SetResolution is for an independent physical output; otherwise
    // it also resizes the native DXGI chain. A Unity source can then stretch a
    // smaller scene. Give the game its previous size back if that picture
    // never reaches this SR input. The upstream "asked" state prevents a
    // second trial until the requested mode or output changes.
    if (!source.Current(frame) || frame.delivered || frame.preparing_sr) missed_size = 0;
    else if (++missed_size >= policy::ScaleRecovery::kMissingFrames && UnityRestore(width, height)) {
      undo = true;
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

  bool UnityRestore(uint32_t& width, uint32_t& height) const noexcept {
    if (!source.Owns(frame)) return false;
    width = source.original.width;
    height = source.original.height;
    return true;
  }

  void Restore() noexcept {
    if (frame.engine == Id::UNITY) {
      if (frame.native_frontend) internal::FollowUnityClient({}, {});
      unity::SetSceneDone(nullptr);
      unity::WantVectors(false);
      if (frame.independent) source.UnityScreen(unity::Last(), frame);
      const bool restore = unity::WantUrp({});
      uint32_t width = 0, height = 0;
      if (UnityRestore(width, height) || event.input.asked) {
        if (unity::Ask(frame.window, width, height, false) && frame.native_frontend && width && height
            && (frame.width != width || frame.height != height)) {
          // The physical HWND is intentionally unchanged; the game's own
          // window procedure receives the logical restore, as in TellSize.
          PostMessageW(frame.window, WM_SIZE, SIZE_RESTORED, MAKELPARAM(width, height));
        }
      } else if ((restore || camera_asked) && !unity::Busy()) unity::AskCamera(frame.window);
    }
#if defined(_WIN64)
    if (frame.independent) {
      if (frame.engine == Id::FROM_SOFTWARE) fromsoft::GiveBack(frame.width, frame.height);
      if (frame.engine == Id::UNREAL && source.Owns(frame)) {
        ue3::Ask(frame.window, source.original.width, source.original.height);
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
    if (frame.independent) source.UnityScreen(last, frame);
    if (frame.native_frontend) internal::FollowUnityClient(frame, source);
    if (frame.native_frontend && !source.current_applied && source.accepted_call
        && source.posted.width && last.calls == source.accepted_call) {
      // An unchanged physical window sends no native WM_SIZE. Notify the
      // application once its own Unity call was accepted, using its real
      // buffer dimensions to stop the upstream bounded SizeNotice.
      const auto width = source.posted.width;
      const auto height = source.posted.height;
      if (unity_size_notice.Due(width, height, frame.width, frame.height, false, now)) {
        PostMessageW(frame.window, WM_SIZE, SIZE_RESTORED, MAKELPARAM(width, height));
      }
    }
    if (frame.native_frontend && source.current_applied) unity_size_notice.Followed(frame.width, frame.height);
    state.orthographic = last.lensKnown && last.orthographic;
    state.vertical_focal = last.lensKnown && !last.orthographic && last.fovDegrees >= 5.f && last.fovDegrees <= 170.f
        ? 1.f / std::tan(last.fovDegrees * std::numbers::pi_v<float> / 360.f) : 0.f;
    const auto& checked = last.urp.checked;
    const bool verified = last.urp.ready && checked.width == frame.output_width && checked.height == frame.output_height;
    const float camera = camera_scale.Update(frame, scale, last.urp.identified, checked.scale, verified,
                                              last.scriptable || !last.event);
    // A Built-in Screen request addresses the logical application buffer,
    // not the URP canvas's physical client extent. Do not let a stale,
    // separate URP target cancel that real request in its main-thread hook.
    const auto target = (frame.native_frontend && !last.scriptable && !last.urp.identified && !last.urp.owned)
        ? unity::UrpTarget{} : unity::UrpTarget{.width = frame.output_width, .height = frame.output_height,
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
    bool undo = false;
    const bool resize = steady >= policy::kUnitySteadyMs && UnityResolution(scale, last, width, height, undo);
    if (resize || action != policy::SceneEventStep::eNothing) {
      if (!unity::Ask(frame.window, width, height, want_scene)) return;
      if (resize) {
        missed_size = 0;
        if (undo) {
          resolution.reached = state.scaled = false;
          source = {};
        } else source.Posted(frame, width, height, last.calls);
      }
      event.Asked(want_scene);
    } else {
      const bool changed_source = frame.independent && source.accepted_call && !source.current_applied
          && !source.requested_from.Matches(frame);
      if (!reconcile && !changed && camera_ms
          && now - camera_ms < (changed_source ? 250u : last.vectors && last.lensKnown ? 5000u : 2000u)) return;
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
      else if (source.Owns(frame) && !ue3::Ask(frame.window, source.original.width, source.original.height)) return;
      source = {};
      resolution.reached = state.scaled = false;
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
      source.Posted(frame, step.width, step.height);
    }
  }

  void Internal(float scale) noexcept {
    state.preparing = false;
    const bool scene = frame.width && frame.height;
    const bool asked = frame.sr && scale > 0.f && scale < 1.f;
    if (frame.engine == Id::UNREAL) {
      if ((asked && (scene || frame.delivered)) || frame.taa_at_scene_size) unreal::Find();
      const auto current = unreal::Snapshot();
      // Snapshot::found includes the previous update's success. A transient
      // pair mismatch while loading does not invalidate a known DX11 CVar.
      // Want itself checks the search state and retries its verified pair.
      if (frame.d3d12 && !current.found) return;
      const bool fits = policy::ScreenPercentageFits(current.screenPercentage, frame.width, frame.output_width)
          || (current.exact && current.screenPercentage <= 0.f && scene);
      // A percentage already supplied by the player, including a native
      // 100%, is authoritative in automatic mode. Engine defaults (<= 0)
      // leave the preset free to make a recommendation.
      if (frame.automatic && current.found && !current.on && current.screenPercentage > 0.f) own_size = true;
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
  const bool different = control.frame.owner && frame.owner != control.frame.owner;
  if (different && frame.independent != control.frame.independent) return false;
  // The Bridge already selected the replacement source on its own turn.
  if (different && frame.independent) control.Restore();
  if (control.frame.owner && frame.independent && frame.window == control.frame.window) {
    // ResizeBuffers can be the last source event before a hot disable.
    control.frame.width = frame.width;
    control.frame.height = frame.height;
    control.source.Observe(frame);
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
  if (different && !frame.independent) {
    // A hidden splash chain may never issue another Present. As in the
    // Bridge's Select, only compare the two actual outputs. A temporary
    // minimize leaves the current lease alone.
    const auto previous = control.frame.window;
    if (!wanted || !frame.owner || !frame.sequence || !frame.window || previous == frame.window
        || IsWindowVisible(previous) || IsIconic(GetAncestor(previous, GA_ROOT))
        || !IsWindowVisible(frame.window) || IsIconic(GetAncestor(frame.window, GA_ROOT))) return false;
    control.Restore();
  }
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
  // Unity truncates its scaled camera dimensions. Preserve the same
  // thirds as SR's size query instead of truncating the rounded UI value.
  const auto [numerator, denominator] = sr::resolution::Fraction(frame.ratio);
  const float scale = control.own_size ? 0.f : static_cast<float>(numerator) / static_cast<float>(denominator);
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

// The player saves its display size immediately after ResizeBuffers returns,
// before the next Present. Use the new application buffer, including any
// rounding Unity applied to Screen.SetResolution.
void OnNativeSourceResized(uintptr_t owner, uint32_t width, uint32_t height) noexcept {
  std::lock_guard lock(control_mutex);
  auto& frame = control.frame;
  if (owner != frame.owner || !frame.native_frontend || frame.engine != Id::UNITY || !control.source.posted.width) return;
  frame.width = width;
  frame.height = height;
  control.source.UnityScreen(unity::Last(), frame);
  internal::FollowUnityClient(frame, control.source);
}

ScreenState Inspect(HWND window) noexcept {
  std::lock_guard lock(control_mutex);
  return control.frame.window == window ? control.state : ScreenState{};
}

// The source resize requested through Unity must not resize the independently
// owned physical chain. Later unrelated window or game size changes stay live.
bool RetainedUnityOutput(HWND window, uint32_t source_width, uint32_t source_height,
                         uint32_t& width, uint32_t& height) noexcept {
  std::lock_guard lock(control_mutex);
  if (control.frame.window != window || !control.frame.owner || !control.frame.independent
      || control.frame.engine != Id::UNITY || !control.source.posted.width) return false;
  const ScreenFrame source{.width = source_width, .height = source_height};
  if (!control.source.posted.Matches(source) && !control.source.Current(source)
      && (control.source.current_applied || control.source.requested_from.Matches(source))) return false;
  width = control.frame.output_width;
  height = control.frame.output_height;
  return width && height;
}

struct RegisterDriver {
  RegisterDriver() noexcept {
    driver.present = &Update;
    driver.release = &Stop;
    driver.applied = &Inspect;
    driver.unity_runtime = +[]() noexcept {
      return unity::Detect() != unity::Runtime::eNone || GetModuleHandleW(L"UnityPlayer.dll");
    };
    driver.retained_unity_output = &RetainedUnityOutput;
    driver.native_source_resized = &OnNativeSourceResized;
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
