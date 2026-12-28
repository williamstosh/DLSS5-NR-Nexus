/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <exception>
#include <filesystem>
#include <memory>
#include <shared_mutex>
#include <string_view>
#include <thread>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline {

struct PacingRetirementTest {
  enum class Failure { FG, FREE, REFLEX, NONE };

  static void RunAutomaticVrr() {
    using d3d12_test::Check;
    static bool dynamic;
    static uint32_t fps;
    static sl::ReflexOptions last;
    static bool reject_boost = false;
    static unsigned boost_attempts = 0;
    funnel_accounting_tests::Restore restore;
    restore.Atomic(&private_reflex_boost);
    restore.Atomic(&reflex_receipt);
    private_reflex_boost = false;
    reflex_receipt = 0;
    reject_boost = false;
    boost_attempts = 0;
    dynamic = false;
    fps = 116;
    Host host;
    host.reflex_options_ = +[](const sl::ReflexOptions& options) {
      last = options;
      if (options.mode == sl::ReflexMode::eLowLatencyWithBoost) {
        ++boost_attempts;
        if (reject_boost) return sl::Result::eErrorUnsupportedInterface;
      }
      return sl::Result::eOk;
    };
    host.SetReflexLimitSource(+[]() noexcept { return std::optional(dlss_mfg::FrameLimitUs(fps)); }, true,
        +[]() noexcept { return dlss_mfg::DynamicOptions{.enabled = dynamic}; });
    host.vrr_.store({.preset_fps = 116, .can_enter = true});
    Check(host.SetReflex(true) == sl::Result::eOk && last.frameLimitUs == dlss_mfg::FrameLimitUs(fps),
          "fixed pacing preserves an explicit cap under VRR");
    Check(last.mode == sl::ReflexMode::eLowLatency && reflex_receipt == REFLEX_ON,
          "private Reflex defaults to On, not Boost");
    private_reflex_boost = true;
    Check(host.SetReflex(true) == sl::Result::eOk && last.mode == sl::ReflexMode::eLowLatencyWithBoost
          && reflex_receipt == REFLEX_BOOST, "successful private Boost reports the actual applied mode");
    private_reflex_boost = false;
    Check(host.SetReflex(true) == sl::Result::eOk && reflex_receipt == REFLEX_ON, "Boost hot-off keeps Reflex");
    reject_boost = true;
    private_reflex_boost = true;
    Check(host.SetReflex(true) == sl::Result::eOk && last.mode == sl::ReflexMode::eLowLatency
          && last.frameLimitUs == dlss_mfg::FrameLimitUs(fps) && reflex_receipt == REFLEX_ON,
          "a rejected Boost request retains working Reflex and the existing cap");
    const auto attempts = boost_attempts;
    Check(host.SetReflex(true) == sl::Result::eOk && boost_attempts == attempts,
          "the same rejected optional Boost is not retried each frame");
    private_reflex_boost = false;
    reject_boost = false;
    host.active_ = 2;
    Check(!host.PendingVrrRelease(2), "an inactive request cannot delay a fixed change");
    dynamic = true;
    Check(host.PendingVrrRelease(2) && !host.PendingVrrRelease(1),
          "only an unchanged pair can retain its accepted rate while the old cap is still active");
    Check(host.SetReflex(true) == sl::Result::eOk && last.frameLimitUs == 0,
          "the producer preopens the next dynamic Sleep before the asynchronous proxy call");
    Check(!host.PendingVrrRelease(2), "a preopened Sleep has already removed the extra cap");
    host.active_ = 0;
    host.vrr_.store({.preset_fps = 116});
    Check(host.SetReflex(true) == sl::Result::eOk && last.frameLimitUs == dlss_mfg::FrameLimitUs(fps),
          "refused Dynamic cannot keep a speculative exemption");
    dynamic = false;
    host.vrr_.store({.preset_fps = 116, .dynamic = true});
    Check(host.SetReflex(true) == sl::Result::eOk && last.frameLimitUs == 0,
          "an observed dynamic driver override can own pacing");
    host.vrr_.store({.preset_fps = 138, .dynamic = true});
    Check(host.SetReflex(true) == sl::Result::eOk && last.frameLimitUs == dlss_mfg::FrameLimitUs(fps),
          "a display change invalidates the previous matching preset");
    Check(host.SetReflex(false) == sl::Result::eOk && !last.frameLimitUs, "automatic VRR teardown");
  }

  static void RunReflexStartFailure(bool fail_setter) {
    namespace game = renodx::addons::dlss5::fg::native_options::internal;
    using d3d12_test::Check;
    struct Token final : sl::FrameToken {
      uint32_t index = 0;
      operator uint32_t() const override { return index; }
    };
    static Token private_token;
    static bool reject_start, reject_options;
    static uint32_t limit;
    static unsigned game_sleeps, private_sleeps, failed_options;
    reject_start = reject_options = false;
    limit = 16667;
    game_sleeps = private_sleeps = failed_options = 0;
    funnel_accounting_tests::Restore restore;
    restore.Atomic(&sl_game::game_limit_us);
    restore.Atomic(&sl_game::game_boost);
    restore.Atomic(&sl_game::output_reflex);
    restore.Atomic(&sl_game::device_sleep);
    restore.Value(&game::reflex_sleep.sleep);
    restore.Value(&game::reflex_sleep.options);
    restore.Value(&game::reflex_sleep.requested);
    restore.Value(&game::reflex_sleep.refused_limit);
    restore.Value(&game::reflex_sleep.yielded);
    restore.Atomic(&game::reflex_sleep.applied_limit);
    game::reflex_sleep.options = +[](const sl::ReflexOptions&) { return sl::Result::eOk; };
    game::reflex_sleep.sleep = +[](const sl::FrameToken&) {
      ++game_sleeps;
      return sl::Result::eOk;
    };
    sl::ReflexOptions options{};
    options.mode = sl::ReflexMode::eLowLatencyWithBoost;
    options.frameLimitUs = 12000;
    Check(game::HookedGameReflexOptions(options) == sl::Result::eOk, "the game has a replayable native wait");

    Host host;
    host.initialized_ = host.game_reflex_ = host.color_only_pacing_ = true;
    host.reflex_options_ = +[](const sl::ReflexOptions&) {
      if (reject_options && reject_start) {
        ++failed_options;
        return sl::Result::eErrorInvalidState;
      }
      return sl::Result::eOk;
    };
    host.new_token_ = +[](sl::FrameToken*& output, const uint32_t* token) {
      private_token.index = *token;
      output = &private_token;
      return sl::Result::eOk;
    };
    host.sleep_ = +[](const sl::FrameToken&) {
      ++private_sleeps;
      return reject_start ? sl::Result::eErrorInvalidState : sl::Result::eOk;
    };
    host.marker_ = +[](sl::PCLMarker, const sl::FrameToken&) { return sl::Result::eOk; };
    host.SetReflexLimitSource(+[]() noexcept { return std::optional(limit); });
    Check(host.SetReflex(true) == sl::Result::eOk && sl_game::output_reflex.load(),
          "an active private writer owns the wait");

    reject_start = true;
    reject_options = fail_setter;
    if (fail_setter) limit = 18182;
    constexpr uint64_t failed_epoch = 2;
    Token game_token;
    for (uint32_t source : {5u, 6u}) {
      game_token.index = source;
      Check(host.BeginFrame(failed_epoch, source, true) == E_FAIL && !sl_game::output_reflex.load(),
            "a failed private start gives the next actual wait back to the game");
      Check(game::HookedGameReflexSleep(game_token) == sl::Result::eOk
                && game_sleeps == source - 4 && sl_game::device_sleep.load().interval == 12000
                && host.BeginFrame(failed_epoch, source, false) == S_FALSE,
            "late preparation does not claim a token that already used the original wait");
    }
    Check(fail_setter ? failed_options >= 2 && private_sleeps == 0
                      : failed_options == 0 && private_sleeps == 2,
          "the fixture exercises the private setter fallback or the actual private Sleep failure");

    reject_start = false;
    const uint64_t recovered_epoch = fail_setter ? failed_epoch : 1u;
    Check(host.BeginFrame(failed_epoch, 6, true) == S_FALSE && host.BeginFrame(recovered_epoch, 7, true) == S_OK
              && sl_game::output_reflex.load() && sl_game::device_sleep.load().interval == limit,
          "only a newer pre-input source can retry the private clock");
    game_token.index = 7;
    Check(game::HookedGameReflexSleep(game_token) == sl::Result::eOk && game_sleeps == 2
              && private_sleeps == (fail_setter ? 1u : 3u)
              && host.BeginFrame(failed_epoch, 6, false) == S_FALSE && host.BeginFrame(recovered_epoch, 7, false) == S_FALSE,
          "recovery creates one private wait and still rejects reordered or duplicate sources");
    if (fail_setter) {
      Check(host.Disable() == S_OK && !sl_game::output_reflex.load()
                && host.BeginFrame(3, 8, true) == S_FALSE,
            "an explicitly stopped writer cannot reclaim the game wait speculatively");
      game_token.index = 8;
      Check(game::HookedGameReflexSleep(game_token) == sl::Result::eOk && game_sleeps == 3,
            "the first source after the explicit Stop keeps its game wait");
      reject_start = true;
      Check(host.BeginFrame(3, 8, false) == E_FAIL && !sl_game::output_reflex.load(),
            "a failed late reactivation leaves the game in control");
      reject_start = false;
      Check(host.BeginFrame(3, 9, true) == S_OK && sl_game::output_reflex.load()
                && private_sleeps == 2 && game_sleeps == 3,
            "only the next pre-input source can recover from the failed reactivation");

      Check(host.Disable() == S_OK && !sl_game::output_reflex.load(), "stop the recovered private clock");
      game_token.index = 10;
      Check(game::HookedGameReflexSleep(game_token) == sl::Result::eOk && game_sleeps == 4,
            "the first game source after Stop used its original wait");
      Check(host.BeginFrame(3, 10, false) == S_FALSE && sl_game::output_reflex.load()
                && host.BeginSubmit(3, 10) == S_FALSE && host.BeginFrame(3, 10, true) == S_FALSE && private_sleeps == 2,
            "a successful late reactivation cannot sleep or issue private markers for a game-paced source");
      game_token.index = 11;
      Check(host.BeginFrame(3, 11, true) == S_OK && private_sleeps == 3
                && game::HookedGameReflexSleep(game_token) == sl::Result::eOk && game_sleeps == 4,
            "pre-input recovery takes exactly the following source");

      Check(host.Disable() == S_OK, "stop before another failed late activation");
      reject_start = true;
      Check(host.BeginFrame(3, 12, false) == E_FAIL && !sl_game::output_reflex.load(),
            "the failed late activation kept the game wait");
      reject_start = false;
      Check(host.Disable() == S_OK && host.BeginFrame(3, 13, true) == S_FALSE
                && !sl_game::output_reflex.load() && private_sleeps == 3,
            "another explicit Stop revoked the outstanding permission to recover");
    }

    // A nonblocking producer never calls BeginFrame before input. Its
    // physical writer starts late, including after an explicit Stop.
    const auto late_epoch = fail_setter ? 4u : recovered_epoch;
    Check(!host.TryResumeAfterNonblockingAdmission(late_epoch, 14), "admission alone cannot take the game wait");
    reject_start = true;
    Check(host.BeginFrame(late_epoch, 14, false) == E_FAIL && !sl_game::output_reflex.load()
              && !host.TryResumeAfterNonblockingAdmission(late_epoch, 14),
          "a failed late source cannot rearm its own wait");
    reject_start = false;
    const auto sleeps = private_sleeps;
    if (fail_setter) {
      Check(!host.TryResumeAfterNonblockingAdmission(late_epoch, 15) && host.BeginFrame(late_epoch, 15, false) == S_FALSE
                && !sl_game::output_reflex.load() && private_sleeps == sleeps,
            "the physical writer retries activation after Stop without taking a game wait");
    }
    game_token.index = 16;
    const auto previous = game_sleeps;
    Check(game::HookedGameReflexSleep(game_token) == sl::Result::eOk && game_sleeps == previous + 1,
          "the admitted source used the game wait");
    {
      std::lock_guard lock(host.intervals_mutex_);
      bool claimed = true;
      std::jthread contender([&] { claimed = host.TryResumeAfterNonblockingAdmission(late_epoch, 16); });
      contender.join();
      Check(!claimed && !sl_game::output_reflex.load(), "busy physical ownership defers recovery without waiting");
    }
    Check(host.TryResumeAfterNonblockingAdmission(late_epoch, 16) && sl_game::output_reflex.load()
              && host.BeginFrame(late_epoch, 15, false) == S_FALSE && host.BeginFrame(late_epoch, 16, false) == S_FALSE
              && host.BeginSubmit(late_epoch, 16) == S_FALSE && private_sleeps == sleeps,
          "a nonblocking acceptance covers older and current game-paced sources without private work");
    game_token.index = 17;
    Check(game::HookedGameReflexSleep(game_token) == sl::Result::eOk && game_sleeps == previous + 1
              && host.BeginFrame(late_epoch, 17, false) == S_OK && private_sleeps == sleeps + 1,
          "only the next accepted source gets a private late wait");
  }

  static void RunLateGameLease() {
    namespace runtime = renodx::addons::dlss5::internal;
    static unsigned shutdowns = 0;
    auto session = std::make_shared<runtime::NexusStreamlineSession>(std::filesystem::path{}, true, false, true,
        dlss_mfg::WindowRead<dlss_mfg::DynamicOptions>{}, 0, nullptr);
    auto& host = session->host;
    Check(!Host::Owned() && !sl_game::game.load(), "fresh standalone host");
    Host::owned_.store(true);
    host.reserved_ = host.initialized_ = true;
    host.shutdown_ = +[] {
      ++shutdowns;
      return sl::Result::eOk;
    };
    host.BindOwner(session);
    ngx_serial::Dx12CoreLease video;
    Check(video.Acquire() && SUCCEEDED(session->Close()) && Host::Owned() && !shutdowns,
          "video lease defers the global Streamline shutdown");
    session.reset();
    {
      renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
      ++runtime::game_dlss_releases_in_flight;
    }
    video.Release();
    Check(Host::Owned() && !shutdowns, "an intervening game release still owns the Core");
    runtime::FinishStreamlineGameRelease(true);
    Check(!Host::Owned() && shutdowns == 1, "last consumer releases the private Core once");
  }

  static void Run(Failure reject) {
    namespace runtime = renodx::addons::dlss5::internal;
    namespace game = renodx::addons::dlss5::fg::native_options::internal;
    using d3d12_test::Check;
    static Failure failure;
    static unsigned fg_off, frees, reflex_off, shutdowns, waits;
    static sl::ReflexOptions last, driver;
    static unsigned game_writes, private_writes;
    static bool reject_restore;
    game_writes = private_writes = 0;
    reject_restore = false;
    failure = reject;
    fg_off = frees = reflex_off = shutdowns = waits = 0;
    funnel_accounting_tests::Restore restore;
    restore.Atomic(&sl_game::game_limit_us);
    restore.Atomic(&sl_game::game_boost);
    restore.Atomic(&sl_game::output_reflex);
    restore.Atomic(&sl_game::device_sleep);
    restore.Value(&game::reflex_sleep.sleep);
    restore.Value(&game::reflex_sleep.options);
    restore.Value(&game::reflex_sleep.requested);
    restore.Value(&game::reflex_sleep.refused_limit);
    restore.Value(&game::reflex_sleep.yielded);
    restore.Atomic(&game::reflex_sleep.applied_limit);
    game::reflex_sleep.options = +[](const sl::ReflexOptions& options) {
      ++game_writes;
      if (reject_restore) return sl::Result::eErrorInvalidState;
      driver = options;
      return sl::Result::eOk;
    };
    sl::ReflexOptions requested{};
    requested.mode = sl::ReflexMode::eLowLatencyWithBoost;
    requested.frameLimitUs = 12000;
    requested.idThread = 47;
    requested.useMarkersToOptimize = true;
    Check(game::HookedGameReflexOptions(requested) == sl::Result::eOk && game_writes == 1,
          "the game sets its contract once before private takeover");
    game::reflex_sleep.sleep = +[](const sl::FrameToken&) {
      ++waits;
      return sl::Result::eOk;
    };
    struct Token final : sl::FrameToken {
      uint32_t index = 1;
      operator uint32_t() const override { return index; }
    } token;
    auto session = std::make_shared<runtime::NexusStreamlineSession>(std::filesystem::path{}, true, false, true,
        dlss_mfg::WindowRead<dlss_mfg::DynamicOptions>{}, 0, nullptr);
    auto& host = session->host;
    Check(!Host::Owned() && !sl_game::game.load(), "private retirement fixture has exclusive ownership");
    Host::owned_.store(true);
    host.reserved_ = host.initialized_ = host.game_reflex_ = true;
    Host::game_interposer_.store(true);
    host.active_ = 2;
    host.resources_in_use_ = true;
    host.set_options_ = +[](const sl::ViewportHandle&, const sl::DLSSGOptions& options) {
      if (options.mode == sl::DLSSGMode::eOff) {
        ++fg_off;
      }
      return (failure == Failure::FG ? sl::Result::eErrorInvalidState : sl::Result::eOk);
    };
    host.free_resources_ = +[](sl::Feature, const sl::ViewportHandle&) {
      ++frees;
      return (failure == Failure::FREE ? sl::Result::eErrorInvalidState : sl::Result::eOk);
    };
    host.reflex_options_ = +[](const sl::ReflexOptions& options) {
      if (options.mode == sl::ReflexMode::eOff) {
        ++reflex_off;
        if (failure == Failure::REFLEX) return sl::Result::eErrorInvalidState;
      }
      ++private_writes;
      last = driver = options;
      return sl::Result::eOk;
    };
    host.new_token_ = +[](sl::FrameToken*&, const uint32_t*) { return sl::Result::eErrorInvalidState; };
    host.shutdown_ = +[] {
      ++shutdowns;
      return sl::Result::eOk;
    };
    host.SetReflexLimitSource(+[]() noexcept { return std::optional<uint32_t>{16667}; });
    auto uncapped = requested;
    uncapped.frameLimitUs = 0;
    Check(game::HookedGameReflexOptions(uncapped) == sl::Result::eOk && game::YieldReflexSleep()
              && game::reflex_sleep.yielded && driver.mode == sl::ReflexMode::eOff,
          "XeLL can own the game wait before the private writer starts");
    Check(host.SetReflex(true) == sl::Result::eOk && sl_game::output_reflex.load()
              && last.frameLimitUs == 16667 && last.mode == sl::ReflexMode::eLowLatencyWithBoost,
          "private writer takes Sleep with the game Boost and stricter cap");
    Check(game::HookedGameReflexOptions(uncapped) == sl::Result::eOk && !game::reflex_sleep.yielded
              && driver.mode == uncapped.mode && driver.frameLimitUs == 16667
              && game::reflex_sleep.applied_limit.load().limit_us == driver.frameLimitUs,
          "a prior XeLL yield cannot turn off the current private wait or report an unapplied cap");
    Check(game::HookedGameReflexOptions(requested) == sl::Result::eOk && driver.frameLimitUs == 16667
              && driver.idThread == 47 && driver.useMarkersToOptimize
              && sl_game::game_limit_us.load() == 12000 && game::reflex_sleep.requested->frameLimitUs == 12000,
          "the game refresh between private Sleep and Present must preserve the tighter device limit");
    Check(host.SetReflex(true) == sl::Result::eOk && driver.frameLimitUs == 16667
              && !driver.useMarkersToOptimize && private_writes == 2
              && host.SetReflex(true) == sl::Result::eOk && private_writes == 2,
          "the private writer restores the shared device mode once after a game refresh");
    host.SetReflexLimitSource(+[]() noexcept {
      auto refresh = *game::reflex_sleep.requested;
      refresh.frameLimitUs = 20000;
      game::HookedGameReflexOptions(refresh);
      return std::optional<uint32_t>{16667};
    });
    Check(host.SetReflex(true) == sl::Result::eOk && driver.frameLimitUs == 20000,
          "a game change during the limit lookup must be included in the next private write");
    host.SetReflexLimitSource(+[]() noexcept { return std::optional<uint32_t>{16667}; });
    auto same = requested;
    same.frameLimitUs = 16667;
    Check(game::HookedGameReflexOptions(same) == sl::Result::eOk && host.SetReflex(true) == sl::Result::eOk
              && !host.applied_extra_us_.load() && last.frameLimitUs == 16667,
          "a matching game interval does not belong to the output");
    auto stricter = requested;
    stricter.frameLimitUs = 20000;
    Check(game::HookedGameReflexOptions(stricter) == sl::Result::eOk && driver.frameLimitUs == 20000
              && host.SetReflex(true) == sl::Result::eOk && last.frameLimitUs == 20000
              && game::HookedGameReflexOptions(requested) == sl::Result::eOk && driver.frameLimitUs == 16667,
          "the incoming game cap can tighten and relax without latching the previous combined interval");
    host.SetReflexLimitSource(nullptr);
    Check(host.SetReflex(true) == sl::Result::eOk && last.frameLimitUs == 12000
              && game::HookedGameReflexOptions(requested) == sl::Result::eOk && driver.frameLimitUs == 12000,
          "switching the output cap off retains the original game cap during a refresh");
    host.SetReflexLimitSource(+[]() noexcept { return std::optional<uint32_t>{16667}; });
    Check(host.SetReflex(true) == sl::Result::eOk && driver.frameLimitUs == 16667
              && game::HookedGameReflexOptions(requested) == sl::Result::eOk && driver.frameLimitUs == 16667
              && host.SetReflex(true) == sl::Result::eOk && !driver.useMarkersToOptimize,
          "the output can tighten again without losing the game contract");
    const auto refreshes = game_writes;
    {
      std::shared_lock flight(host.lifetime_);
      HRESULT busy = S_OK;
      std::jthread contender([&] { busy = session->DisableForHandoff(true); });
      contender.join();
      Check(busy == DXGI_ERROR_WAS_STILL_DRAWING && !session->Unavailable() && sl_game::output_reflex.load()
                && game::HookedGameReflexSleep(token) == sl::Result::eOk && waits == 0 && !fg_off,
            "an in-flight private wait prevents early transfer or a second game wait");
    }
    const auto stopped = session->Disable();
    const auto stage = (reject == Failure::FG ? "slDLSSGSetOptions(off)"
        : reject == Failure::FREE ? "slFreeResources" : "slReflexSetOptions(off)");
    const auto after_fg = (reject == Failure::FG ? 0u : 1u);
    Check(FAILED(stopped) && session->Unavailable() && !sl_game::output_reflex.load()
              && std::string_view(host.LastStage()) == stage && host.LastResult() == sl::Result::eErrorInvalidState
              && fg_off == 1 && frees == after_fg && reflex_off == after_fg
              && host.BeginFrame(1, 2) == S_FALSE && !shutdowns,
          "a failed disable yields Sleep without discarding SDK cleanup or pre-opening a stale interval");
    ++token.index;
    reject_restore = true;
    Check(game::HookedGameReflexSleep(token) == sl::Result::eOk && waits == 1 && game_writes == refreshes + 1,
          "a rejected replay does not suppress or double the resumed game wait");
    reject_restore = false;
    ++token.index;
    Check(game::HookedGameReflexSleep(token) == sl::Result::eOk && waits == 2 && game_writes == refreshes + 2
              && driver.frameLimitUs == 12000 && driver.mode == sl::ReflexMode::eLowLatencyWithBoost
              && driver.idThread == 47 && driver.useMarkersToOptimize
              && sl_game::game_limit_us.load() == 12000 && sl_game::game_boost.load(),
          "the next game token executes exactly one wait with the original cap and Boost intact");

    {
      RuntimeLock lock(runtime::runtime_mutex);
      ++runtime::game_dlss_releases_in_flight;
    }
    const auto closed = session->Close();
    std::weak_ptr retained = session;
    session.reset();
    const bool deferred = !retained.expired() && !shutdowns;
    failure = Failure::NONE;
    // A stale cleanup must not publish a second release over a newer claim.
    sl_game::output_reflex.store(true);
    runtime::FinishStreamlineGameRelease(true);
    Check(FAILED(closed) && deferred && retained.expired() && shutdowns == 1 && !Host::Owned()
              && sl_game::output_reflex.load() && last.mode == sl::ReflexMode::eOff && !last.frameLimitUs
              && fg_off == (reject == Failure::FG ? 3u : 1u) && frees == (reject == Failure::FREE ? 3u : 1u)
              && reflex_off == (reject == Failure::REFLEX ? 3u : 1u) && waits == 2,
          "the last game NGX release retries only pending operations and shuts down once");
    sl_game::output_reflex.store(false);
    ++token.index;
    Check(game::HookedGameReflexSleep(token) == sl::Result::eOk && waits == 3
              && driver.frameLimitUs == 12000 && driver.mode == sl::ReflexMode::eLowLatencyWithBoost
              && game_writes == refreshes + (reject == Failure::FREE ? 2u : 3u),
          "a delayed private off must not silently clear the game limiter again");
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline

namespace private_streamline_retirement_cases {

inline int Run() {
  namespace addon = renodx::addons::dlss5;
  namespace runtime = addon::internal;
  static std::atomic_bool sdk_entered = false;
  static std::atomic_bool allow_sdk_return = false;
  static uintptr_t handle_storage = 0;
  auto* const handle = reinterpret_cast<NVSDK_NGX_Handle*>(&handle_storage);
  const auto sdk_create = +[](ID3D12GraphicsCommandList*, NVSDK_NGX_Feature,
                            NVSDK_NGX_Parameter*, NVSDK_NGX_Handle** output) -> NVSDK_NGX_Result {
    sdk_entered.store(true);
    allow_sdk_return.wait(false);
    *output = reinterpret_cast<NVSDK_NGX_Handle*>(&handle_storage);
    return NVSDK_NGX_Result_Success;
  };
  const auto wait_until = [](auto predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate()) {
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::yield();
    }
    return true;
  };

  reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
  using Test = addon::temporal_backend::standalone_xefg::streamline::PacingRetirementTest;
  try {
    for (const auto reject : {Test::Failure::FG, Test::Failure::FREE, Test::Failure::REFLEX}) {
      Test::Run(reject);
    }
    Test::RunLateGameLease();
    Test::RunAutomaticVrr();
    Test::RunReflexStartFailure(true);
    Test::RunReflexStartFailure(false);
    std::puts("PASS Streamline shared Reflex evidence=MOCK game-refresh handoff restore-retry delayed-off failed-start");
  } catch (const std::exception& error) {
    std::cerr << "FAIL private Streamline pacing retirement: " << error.what() << '\n';
    return 1;
  }
  auto& create = runtime::ngx_slot_real[0].create;
  const auto previous = std::exchange(create, reinterpret_cast<void*>(sdk_create));
  addon::bridge::OwnedParameters input;
  NVSDK_NGX_Handle* output = nullptr;
  auto result = NVSDK_NGX_Result_Fail;
  std::thread producer([&] {
    result = runtime::HookedCreateFeatureSlot<0>(nullptr, runtime::kFeatureDlss, &input, &output);
  });
  const bool entered = wait_until([] { return sdk_entered.load(); });
  bool sdk_returned_before_publication = false;
  bool denied_until_publication = false;
  if (entered) {
    addon::RuntimeLock runtime_lock(runtime::runtime_mutex);
    allow_sdk_return.store(true);
    allow_sdk_return.notify_one();
    sdk_returned_before_publication = wait_until([] { return addon::ngx_serial::inside.load() == 0; })
        && !runtime::create_contracts.contains(handle);
    // This is the actual early shutdown reservation, not the SDK call
    // counter. The producer needs runtime_mutex to publish the new owner.
    std::unique_lock finalizer(runtime::dx12_source_create_admission, std::try_to_lock);
    denied_until_publication = !finalizer.owns_lock();
  } else {
    allow_sdk_return.store(true);
    allow_sdk_return.notify_one();
  }
  producer.join();
  create = previous;

  std::unique_lock after_publication(runtime::dx12_source_create_admission, std::try_to_lock);
  const bool recorded = runtime::create_contracts.contains(handle);
  {
    addon::RuntimeLock runtime_lock(runtime::runtime_mutex);
    runtime::ForgetSourceHandleLocked(handle);
  }
  if (!entered || !sdk_returned_before_publication || !denied_until_publication
      || !after_publication.owns_lock() || !NVSDK_NGX_SUCCEED(result) || output != handle || !recorded) {
    std::cerr << "FAIL private Streamline close admission: entered=" << entered
              << " before_publication=" << sdk_returned_before_publication
              << " denied=" << denied_until_publication << " published=" << recorded << '\n';
    return 1;
  }
  return 0;
}

}  // namespace private_streamline_retirement_cases
