/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstring>
#include <thread>

#include "../temporal/dlss_mfg_reflex_sync.hpp"

namespace dlss_mfg_reflex_sync_cases {
namespace native = renodx::addons::dlss5::fg::native_options;
namespace sync = renodx::addons::dlss5::temporal_backend::dlss_mfg::reflex_sync;
namespace markers = renodx::addons::dlss5::temporal_backend::dlss_mfg::present;

inline void RunPresents(IUnknown* face, IUnknown* device) {
  const auto id = reinterpret_cast<uintptr_t>(device);
  const auto app = [&](uint64_t frame, uint32_t type, uintptr_t queue = 1) {
    sync::Scope::ObserveApplication(queue, {.version = markers::VERSION, .frame = frame, .type = type},
                                    true, renodx::utils::directx::NativeIdentity, [&] { return queue == 8 ? id + 1 : id; });
  };
  auto submit = [&](uint64_t frame) {
    const sync::Scope proxy(face);
    app(frame, markers::START);
    app(frame, markers::END);
    return proxy.PresentTicket();
  };
  const auto drive = [&](markers::Worker& worker, uint64_t frame, uint32_t type, uintptr_t queue = 2, bool ok = true) {
    worker.Observe(queue, {.version = markers::VERSION, .frame = frame, .type = type}, id, ok);
  };
  markers::Worker worker;
  for (uint32_t count = 1; count <= 6; ++count) {
    const uint64_t frame = 0x100000000ull + count;
    const sync::Scope proxy(face);
    app(frame, markers::START);
    drive(worker, frame, markers::RENDER_START);
    Check(!proxy.PresentTicket().generation, "out-of-band work can begin before proxy acceptance");
    app(frame, markers::END);
    const auto pending = proxy.PresentTicket();
    for (uint32_t i = 0; i < count; ++i) {
      drive(worker, frame, markers::PRESENT_START);
      drive(worker, frame, markers::PRESENT_END);
    }
    Check(!pending.Read(), "a partial group never supplies a submission count");
    drive(worker, frame, markers::RENDER_END);
    Check(pending.Read() == count, "only completed out-of-band Present pairs count");
  }
  const auto delayed = submit(20);
  std::thread other([&] {
    markers::Worker consumer;
    for (auto kind : {9u, 11u, 12u, 10u}) drive(consumer, 20, kind);
  });
  other.join();
  Check(delayed.Read() == 1, "driver completions can follow the proxy scope on another thread");
  const auto collision = submit(20 + (1ull << 32));
  Check(collision.generation && !delayed.Read(), "slot reuse cannot return a stale frame with the same low bits");
  for (uint64_t frame = 30; frame <= 36; ++frame) {
    const auto pending = submit(frame);
    if (frame == 30) app(frame, markers::START);
    if (frame == 31) submit(frame);
    worker.Observe(2, {.frame = frame, .type = 9}, frame == 32 ? id + 1 : id, true);
    drive(worker, frame, 11, 2, frame != 33);
    drive(worker, frame, 12, frame == 34 ? 3 : 2);
    if (frame == 35) drive(worker, frame, 12);
    drive(worker, frame == 36 ? frame + 1 : frame, 10);
    Check(!pending.Read(), "ambiguous ID, device, queue, token, marker failure or reorder yields no sample");
  }
  {
    const sync::Scope proxy(face);
    app(40, markers::START);
    app(40, markers::END, 7);
    Check(!proxy.PresentTicket().generation, "a different queue cannot finish the application pair");
  }
  {
    const sync::Scope proxy(face);
    app(41, markers::START, 8);
    app(41, markers::END, 8);
    Check(!proxy.PresentTicket().generation, "a different device cannot begin the application pair");
  }
  app(42, markers::START);
  const auto duplicate = submit(42);
  const auto third = submit(42);
  for (auto kind : {9u, 11u, 12u, 10u}) drive(worker, 42, kind);
  Check(!duplicate.generation && !third.generation && !markers::Ticket::Pending(42),
        "an external start poisons repeated IDs until the slot is recycled");
  Check(submit(106).generation && markers::Ticket::Pending(106), "a new ID can reuse an ambiguous slot");
  const sync::Accepted active{4, 220};
  Check(sync::Accepted{2, 220}.RateChanged(active) && sync::Accepted{4, 116}.RateChanged(active)
            && !sync::Accepted{4, 220, 2}.RateChanged(active) && !sync::Accepted{}.RateChanged(active),
        "only an accepted change of ceiling or target invalidates the preceding group");
}

inline void RunStartupMaximum() {
  namespace driver = renodx::addons::dlss5::driver_game_settings;
  using Scope = driver::StreamlineStartupScope;
  driver::Snapshot profile{.status = 0, .fps = {0, true, 0},
      .mfg = {.status = 0, .mode = {0, true, 0}, .fixed_count = {0, true, 0}, .max_count = {0, true, 0}}};
  Check(Scope::Request(profile, false, 4) == 4 && !Scope::Request(profile, true, 4)
            && !Scope::Request(profile, false, 0) && !Scope::Request(profile, false, 1)
            && !Scope::Request(profile, false, 6) && !Scope::Request({}, false, 3),
        "only an explicit, restrictive startup ceiling with known unlimited settings is eligible");
  for (auto* field : {&profile.fps, &profile.mfg.mode, &profile.mfg.fixed_count, &profile.mfg.max_count}) {
    field->value = 1;
    Check(!Scope::Request(profile, false, 4), "leave existing profile controls intact");
    field->value = 0;
    field->status = -1;
    Check(!Scope::Request(profile, false, 4), "no startup substitution on unreadable settings");
    field->status = 0;
  }

  constexpr auto key = driver::kDynamicMaxCount;
  constexpr uint32_t version = sizeof(Scope::Data) | (1u << 16);
  static int32_t status;
  static uint32_t calls;
  calls = 0;
  status = 0;
  const auto read = +[](void*, void*, uint32_t, Scope::Data*) { ++calls; return status; };
  Scope::Data setting{.version = version, .id = key};
  const auto caller = reinterpret_cast<const void*>(read);
  const auto resolve = +[](const void* entry) noexcept -> const void* {
    return entry == GetModuleHandleW(L"kernel32.dll") ? nullptr : entry;
  };
  auto observe = [&](uint32_t id) {
    const auto before = calls;
    Check(Scope::Forward(read, caller, resolve, &profile, &profile.mfg, id, &setting) == status && calls == before + 1,
          "pass through a single native DRS result");
    return setting.current[0];
  };
  Check(!observe(key), "no DRS edit outside private startup");
  {
    const Scope scope(4);
    Scope::Forward(read, GetModuleHandleW(L"kernel32.dll"), resolve, &profile, &profile.mfg, key, &setting);
    Check(!setting.current[0] && !scope.Consumer(), "other images on the startup thread keep the real profile");
    {
      const Scope nested(0);
      Check(!observe(key), "a nested initialization masks the outer request");
    }
    std::thread foreign([&] { Scope::Forward(read, caller, resolve, &profile, &profile.mfg, key, &setting); });
    foreign.join();
    Check(!setting.current[0] && !observe(0x104D6667), "the caller thread and dynamic key are both required");
    setting.current[0] = 1;
    Check(observe(key) == 1, "a newly applied external ceiling is not replaced");
    setting.current[0] = 0;
    for (auto* field : {&setting.version, &setting.type, &setting.id}) {
      *field ^= 1;
      Check(!observe(key), "a changed DRS layout or identity passes through");
      *field ^= 1;
    }
    status = -160;
    Check(!observe(key) && !scope.Consumer(), "a missing driver value is not a successful read");
    status = 0;
    auto expected = setting;
    expected.current[0] = 3;
    Check(observe(key) == 3 && scope.Consumer() == caller && !std::memcmp(&setting, &expected, sizeof(setting)),
          "only the returned dynamic generated count changes");
    setting.current[0] = 0;
    Scope::Forward(read, &calls, resolve, &profile, &profile.mfg, key, &setting);
    Check(!setting.current[0] && scope.Consumer() == caller, "the ceiling belongs to a single state endpoint");
  }
  setting.current[0] = 0;
  Check(!observe(key), "the original game and driver UI reads remain unmodified");

  constexpr auto ota = driver::kStreamlineOverride;
  setting.id = ota;
  setting.current[0] = 1;
  const auto game = GetModuleHandleW(L"kernel32.dll");
  {
    const Scope plugins(0, GetModuleHandleW(nullptr));
    Scope::Forward(read, game, resolve, &profile, &profile.mfg, ota, &setting);
    Check(setting.current[0] == 1 && !plugins.Isolated(), "game interposer keeps its OTA override");
    std::thread other([&] { Scope::Forward(read, caller, resolve, &profile, &profile.mfg, ota, &setting); });
    other.join();
    Check(setting.current[0] == 1 && !plugins.Isolated(), "concurrent DRS consumers are outside slInit");
    {
      const Scope nested(3);
      Check(observe(ota) == 1, "the device ceiling cannot change the selected plugin image");
    }
    status = -160;
    Check(observe(ota) == 1 && !plugins.Isolated(), "a failed read cannot select local plugins");
    status = 0;
    for (auto* field : {&setting.version, &setting.type, &setting.id}) {
      *field ^= 1;
      Check(observe(ota) == 1 && !plugins.Isolated(), "only change a matching DRS DWORD");
      *field ^= 1;
    }
    setting.id = key;
    setting.current[0] = 0;
    Check(!observe(key) && !plugins.Consumer(), "plugin selection leaves the driver's multiplier intact");
    setting.id = ota;
    Check(!observe(ota) && !plugins.Isolated(), "an existing local plugin selection needs no substitution");
    setting.current[0] = 1;
    auto expected = setting;
    expected.current[0] = 0;
    Check(!observe(ota) && plugins.Isolated() && !std::memcmp(&setting, &expected, sizeof(setting)),
          "only the local interposer's returned OTA flag changes");
  }
  setting.current[0] = 1;
  Check(observe(ota) == 1, "the saved driver override remains visible after startup");

  using Rate = renodx::addons::dlss5::temporal_backend::dlss_mfg::LiveRateStatus;
  Rate rate{.delivered = 6, .dynamic = {.enabled = true, .maximum = 4}, .driver_status_valid = true, .driver_maximum = 4};
  Check(!rate.CurrentMaximum(), "an accepted sync field does not enforce an inactive driver's cap");
  rate.startup_maximum = 4;
  Check(!rate.CurrentMaximum(), "an actual overshoot never confirms the maximum");
  rate.delivered = 4;
  Check(rate.CurrentMaximum() == 4 && !rate.MaximumNeedsRestart(), "the plugin uses the startup ceiling");
  rate.dynamic.maximum = rate.driver_maximum = 2;
  Check(rate.CurrentMaximum() == 4 && rate.MaximumNeedsRestart(), "the fallback selector has no live maximum");
  rate.delivered = 2;
  rate.driver_status_valid = false;
  Check(!rate.CurrentMaximum() && !rate.MaximumNeedsRestart(), "an unavailable driver report cannot identify the selector");
  rate.driver_status_valid = true;
  rate.driver_dynamic = true;
  Check(rate.CurrentMaximum() == 2 && !rate.MaximumNeedsRestart(), "a tighter driver maximum applies live");
  rate.dynamic.maximum = 6;
  rate.driver_maximum = 4;
  Check(rate.CurrentMaximum() == 4 && rate.MaximumNeedsRestart(), "the startup cap still bounds upward edits");
  rate.dynamic.maximum = 0;
  Check(rate.MaximumNeedsRestart(), "removing the startup maximum requires plugin recreation");
}

inline void Run(IUnknown* face, IUnknown* device, IUnknown* other) {
  RunStartupMaximum();
  RunPresents(face, device);
  static sync::Parameters seen;
  static uint32_t calls;
  static int32_t result;
  static bool same_packet;
  static sync::Parameters input;
  input = {.version = sync::VERSION, .pacing = {1024, 2048, 333}, .generation = 5, .maximum = 6, .target_fps = 240};
  calls = 0;
  result = 0;
  const auto driver = +[](IUnknown*, sync::Parameters* p) {
    ++calls;
    same_packet = p == &input;
    if (p) seen = *p;
    return result;
  };
  const auto forward = [&](IUnknown* owner) {
    return sync::Scope::Forward(driver, owner, &input, renodx::utils::directx::NativeIdentity);
  };
  const auto bypass = [&](IUnknown* owner) {
    const auto before = calls;
    Check(forward(owner) == result && before + 1 == calls && same_packet, "forward unowned Reflex Sync once unchanged");
  };
  bypass(device);
  {
    const sync::Scope scope(face, 2);
    bypass(other);
    {
      const sync::Scope nested;
      bypass(device);
    }
    std::thread foreign([&] { forward(device); });
    foreign.join();
    Check(same_packet && !scope.Result().maximum, "nested, other-device and foreign-thread calls stay unowned");
    const auto before = calls;
    const auto original = input;
    auto expected = input;
    expected.maximum = 2;
    Check(forward(device) == 0 && calls == before + 1 && !same_packet && !std::memcmp(&seen, &expected, sizeof(seen))
              && !std::memcmp(&input, &original, sizeof(input))
              && scope.Result().maximum == 2 && scope.Result().target_fps == 240,
          "only the ceiling changes on the same native device, including steady bEnable=0 updates");
    result = -1;
    Check(forward(device) == result && calls == before + 2 && !scope.Result().maximum && !scope.Result().target_fps,
          "an ambiguous driver error is never retried or published as an accepted ceiling");
    result = -5;
    Check(forward(device) == result && calls == before + 4 && same_packet && !scope.Result().maximum,
          "an invalid custom parameter falls back once without claiming a failed original request");
    result = 0;
    for (unsigned i = 0; i < 7; ++i) {
      input = original;
      switch (i) {
        case 0: ++input.version; break;
        case 1: input.maximum = 0; break;
        case 2: input.target_fps = 0; break;
        case 3: input.flags = 2; break;
        case 4: input.flags = 4; break;
        case 5: input.reserved = 1; break;
        case 6: input.reserved_tail.back() = 1; break;
      }
      bypass(device);
      Check(!scope.Result().maximum && !scope.Result().target_fps, "unknown and disabled requests have no driver receipt");
    }
    input = original;
  }
  bypass(device);
  input.flags = 1;
  input.maximum = 4;
  input.target_fps = 120;
  sync::Accepted refusal;
  for (const auto expected_calls : {2u, 1u}) {
    const auto before = calls;
    const sync::Scope scope(face, 2, refusal);
    const auto reject_change = +[](IUnknown*, sync::Parameters* p) {
      ++calls;
      return p == &input ? 0 : -5;
    };
    Check(sync::Scope::Forward(reject_change, device, &input, renodx::utils::directx::NativeIdentity) == 0
              && calls == before + expected_calls && scope.Result().maximum == 4 && scope.Result().rejected_maximum == 2,
          "keep the accepted native ceiling and do not retry a rejected edit every frame");
    refusal = scope.Result();
  }
  for (auto ceiling : {0u, 1u, 4u, 6u}) {
    const sync::Scope scope(reinterpret_cast<uintptr_t>(device), ceiling);
    bypass(face);
    Check(scope.Result().maximum == 4 && scope.Result().target_fps == 120,
          "automatic and equal or higher caps preserve the driver's own settings");
  }
}

inline void RunGame(IDXGISwapChain* chain, IUnknown* device,
                    const renodx::addons::dlss5::output_framerate::OutputIdentity& output,
                    renodx::addons::dlss5::temporal_backend::dlss_mfg::DynamicOptions* dynamic) {
  namespace adapter = native::internal;
  static IUnknown* owner;
  static uint32_t calls, ceiling;
  static int32_t status;
  owner = device;
  calls = ceiling = 0;
  status = 0;
  const auto original = std::exchange(adapter::set_reflex_sync, +[](IUnknown*, sync::Parameters* parameters) {
    ++calls;
    ceiling = parameters->maximum;
    return status;
  });
  const auto submit = +[](IDXGISwapChain*, UINT, UINT, bool&) -> HRESULT {
    sync::Parameters request{.version = sync::VERSION, .maximum = 4, .target_fps = 120};
    adapter::HookedSetReflexSync(owner, &request);
    return request.maximum == 4 ? S_OK : E_FAIL;
  };
  const auto present = std::exchange(adapter::state.present, submit);
  const auto present1 = std::exchange(adapter::state.present1,
      +[](IDXGISwapChain* output, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS*, bool& skip) {
        return adapter::HookedPresent(output, interval, flags, skip);
      });
  bool skip = false;
  const auto epoch = native::ReadGameMfgAppliedOptions(output)->history_epoch;
  for (auto maximum : {0u, 2u, 6u, 0u}) {
    dynamic->maximum = maximum;
    const auto before = calls;
    const auto hr = before % 2 == 0 ? adapter::HookedPresent(chain, 0, 0, skip)
                                    : adapter::HookedPresent1(chain, 0, 0, nullptr, skip);
    const auto current = native::ReadGameMfgAppliedOptions(output);
    Check(hr == S_OK && before + 1 == calls && current && current->history_epoch == epoch
              && current->dynamic == *dynamic && ceiling == (maximum == 2 ? 2u : 4u)
              && current->driver_maximum == ceiling && current->driver_target_fps == 120,
          "Present and Present1 accept only a more restrictive dynamic ceiling on the selected output");
  }
  dynamic->maximum = 2;
  Check(adapter::HookedPresent(chain, 0, DXGI_PRESENT_TEST, skip) == S_OK && ceiling == 4, "a test Present is unowned");
  adapter::state.present1 = +[](IDXGISwapChain* current, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS*, bool& skip) {
    Check(adapter::HookedPresent(current, interval, DXGI_PRESENT_TEST, skip) == S_OK && ceiling == 4,
          "a nested test Present masks the parent limit");
    ReceiptSwapchain unrelated(nullptr);
    Check(adapter::HookedPresent(&unrelated, interval, flags, skip) == S_OK && ceiling == 4,
          "a different nested chain cannot consume the parent request");
    return adapter::HookedPresent(current, interval, flags, skip);
  };
  Check(adapter::HookedPresent1(chain, 0, 0, nullptr, skip) == S_OK && ceiling == 2,
        "only the original chain forwards the current request");
  status = -1;
  Check(adapter::HookedPresent(chain, 0, 0, skip) == S_OK && ceiling == 2
            && !native::ReadGameMfgAppliedOptions(output)->driver_maximum, "the game cannot retain a failed ceiling");
  dynamic->maximum = 0;
  adapter::state.present = present;
  adapter::state.present1 = present1;
  adapter::set_reflex_sync = original;
  owner = nullptr;
}
}  // namespace dlss_mfg_reflex_sync_cases
