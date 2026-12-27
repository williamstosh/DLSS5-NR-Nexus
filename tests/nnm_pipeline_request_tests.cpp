// SPDX-License-Identifier: MIT
#include "nnm_pipeline_request.hpp"

#include <cstdlib>
#include <array>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <shared_mutex>

namespace reshade {
namespace api { struct effect_runtime {}; }
namespace log { enum class level { info, warning }; }
}

// Exercise the actual production consumer against the existing profile
// transaction boundary. The disk-backed profile cases test that boundary.
namespace renodx::addons::dlss5::internal {
inline int64_t mock_now = 0;
inline bool mock_output = true, fg_pending = false, fail_receipt = false;
inline std::map<std::string, std::string> ini;
inline constexpr char kConfigSection[] = "test";
struct {
  std::shared_mutex mutex;
  bool global_writable = true;
} present_restore_configuration;
inline auto SteadyNowNs() { return mock_now; }
inline auto ReadPresentRestoreRaw(const char* key) -> std::optional<std::string> {
  const auto it = ini.find(key);
  return it == ini.end() ? std::nullopt : std::optional<std::string>(it->second);
}
namespace configuration {
inline void Set(void*, const char*, const char* key, const char* value) {
  if (!fail_receipt) ini[key] = value;
}
}
namespace pipeline_preset {
enum class Adapter { UNKNOWN, NVIDIA };
struct Evidence {
  Adapter adapter = Adapter::NVIDIA;
  scene_feed::Availability availability = scene_feed::Availability::VALID;
};
}
inline bool MatchRuntimeOutput(reshade::api::effect_runtime*) { return mock_output; }
inline bool SceneOutput(reshade::api::effect_runtime*) { return mock_output; }
inline auto ReadFrameGenerationWindow(reshade::api::effect_runtime*, bool, int64_t) {
  struct Window { int actual; };
  return Window{};
}
inline auto ReadPipelineEvidence(reshade::api::effect_runtime*, int) { return pipeline_preset::Evidence{}; }
inline bool FgConfigurationPending() { return fg_pending; }
inline void Log(reshade::log::level, const std::string&) {}
namespace profile_ui {
namespace data {
constexpr std::array<std::string_view, 3> SLOT_IDS{"official_lite", "official_balanced", "official_max"};
}
enum class Action { NONE, SWITCH };
inline Action pending_action = Action::NONE;
inline bool loaded = true, writable = true, dirty = false, save_failed = false, busy = false;
inline struct { bool recovery_failed = false; } reset;
inline struct { bool pending = false; } first_install;
inline struct { std::string selected; } state;
inline std::string notice;
inline std::function<bool()> interaction_busy;
inline std::function<void(bool)> completion;
inline int requests = 0, last_slot = -1;
inline bool Busy() { return busy; }
inline bool Resetting() { return false; }
inline bool Request(Action, int slot, reshade::api::effect_runtime*, std::function<void(bool)> callback) {
  ++requests;
  last_slot = slot;
  busy = true;
  completion = std::move(callback);
  return true;
}
inline void Complete(bool success) {
  busy = false;
  completion(success);
  completion = {};
}
}
#include "nnm_pipeline_apply.hpp"
}

int main() {
  using namespace renodx::addons::dlss5;
  using namespace nnm_pipeline;
  auto fail = [](bool ok, const char* name) {
    if (!ok) {
      std::cerr << name << '\n';
      std::exit(1);
    }
  };
  auto r = Parse("0123456789abcdef0123456789abcdef:balanced");
  fail(r.has_value() && r->goal == Goal::BALANCED, "balanced request");
  fail(Parse("0123456789abcdef0123456789abcdef:low_latency")->goal == Goal::LOW_LATENCY, "low latency request");
  fail(Parse("0123456789abcdef0123456789abcdef:smooth")->goal == Goal::SMOOTH, "smooth request");
  fail(OfficialSlot(Goal::LOW_LATENCY) == 0 && OfficialSlot(Goal::BALANCED) == 1
           && OfficialSlot(Goal::SMOOTH) == 2, "unified Lite, Balanced and Max slot mapping");
  fail(!Parse("UNTRUSTED:balanced"), "invalid id");
  fail(!Parse("0123456789abcdef0123456789abcdef:unknown"), "unknown goal");
  fail(ReceiptState(*r, Receipt(*r, State::SAVED)) == State::SAVED, "saved receipt");
  fail(!ReceiptState(*r, "abcdef0123456789abcdef0123456789:saved"), "different request");
  fail(ReceiptState(*r, Receipt(*r, State::APPLYING)) == State::APPLYING, "applying state distinguishes interruption");
  using scene_feed::Availability;
  fail(!Ready(false, true, false, Availability::VALID, 4'000'000'000LL), "no output");
  fail(!Ready(true, false, false, Availability::VALID, 4'000'000'000LL), "no adapter");
  fail(!Ready(true, true, true, Availability::VALID, 4'000'000'000LL), "busy");
  fail(!Ready(true, true, false, Availability::UNKNOWN, 1'000'000'000LL), "wait while learning");
  fail(Ready(true, true, false, Availability::VALID, 1'000'000'000LL), "actual guide available");
  fail(Ready(true, true, false, Availability::ABSENT, 1'000'000'000LL), "actual absent");
  fail(Ready(true, true, false, Availability::UNKNOWN, 4'000'000'000LL), "bounded unknown, no fabricated evidence");
  namespace runtime = renodx::addons::dlss5::internal;
  namespace profile = runtime::profile_ui;
  reshade::api::effect_runtime effect;
  auto tick = [&] {
    runtime::mock_now += 250'000'000LL;
    runtime::ConsumeNnmPipelineRequest(&effect);
  };
  auto start = [](char digit, const char* goal, std::string_view selected) {
    runtime::ini[REQUEST_KEY] = std::string(32, digit) + ":" + goal;
    runtime::ini.erase(RESULT_KEY);
    profile::state.selected = selected;
  };
  auto status = [](State state) {
    return ReceiptState(*Parse(runtime::ini[REQUEST_KEY]), runtime::ini[RESULT_KEY]) == state;
  };
  start('1', "balanced", "official_balanced");
  runtime::mock_output = false;
  tick();
  fail(profile::requests == 0 && !runtime::ini.contains(RESULT_KEY), "wait for real output");
  runtime::mock_output = true;
  tick();
  fail(profile::requests == 1 && profile::last_slot == 1 && status(State::APPLYING), "route to actual official slot");
  tick();
  fail(profile::requests == 1 && status(State::APPLYING), "wait for transaction completion");
  profile::Complete(true);
  profile::dirty = true;
  tick();
  fail(status(State::APPLYING), "wait for profile storage completion");
  profile::dirty = false;
  tick();
  fail(status(State::SAVED), "publish saved only after complete transaction and storage");
  tick();
  fail(profile::requests == 1 && status(State::SAVED), "completed request never reapplied");
  start('2', "smooth", "official_lite");
  tick();
  fail(profile::requests == 1 && status(State::INTERRUPTED), "superseded selection never reapplied");
  start('3', "low_latency", "official_lite");
  runtime::present_restore_configuration.global_writable = false;
  tick();
  fail(profile::requests == 1 && !runtime::ini.contains(RESULT_KEY), "read-only config cannot be changed");
  runtime::present_restore_configuration.global_writable = true;
  tick();
  fail(profile::requests == 2 && profile::last_slot == 0 && status(State::APPLYING), "Lite uses ordinary slot transaction");
  profile::Complete(false);
  tick();
  fail(status(State::FAILED), "failure cannot be mistaken for already selected slot");
  start('4', "smooth", "official_max");
  runtime::ini[RESULT_KEY] = Receipt(*Parse(runtime::ini[REQUEST_KEY]), State::APPLYING);
  runtime::fail_receipt = true;
  tick();
  runtime::fail_receipt = false;
  tick();
  fail(profile::requests == 2 && status(State::INTERRUPTED), "retry interruption receipt without reapplying");
  start('5', "smooth", "official_max");
  tick();
  fail(profile::requests == 3 && profile::last_slot == 2 && status(State::APPLYING), "Max uses ordinary slot transaction");
  profile::Complete(true);
  profile::dirty = profile::save_failed = true;
  tick();
  fail(status(State::FAILED), "profile write failure cannot claim saved");
  std::cout << "29/29 pipeline request contract and consumer tests passed\n";
}
