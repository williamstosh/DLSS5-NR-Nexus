// SPDX-License-Identifier: MIT
// Composed after the profile runtime, before OnProfilePresent.

inline void ConsumeNnmPipelineRequest(reshade::api::effect_runtime* runtime) {
  namespace request = nnm_pipeline;
  struct Pending {
    std::string id;
    int64_t first_seen_ns = 0;
    std::shared_ptr<std::optional<bool>> completion;
  };
  static Pending pending;
  static int64_t next_probe_ns = 0;
  const auto now = SteadyNowNs();
  if (now < next_probe_ns) return;
  next_probe_ns = now + 250'000'000LL;
  const auto raw = ReadPresentRestoreRaw(request::REQUEST_KEY);
  if (!raw) return;
  const auto parsed = request::Parse(*raw);
  if (!parsed) return;
  const auto saved_receipt = ReadPresentRestoreRaw(request::RESULT_KEY);
  const auto previous = saved_receipt ? request::ReceiptState(*parsed, *saved_receipt) : std::nullopt;
  if (previous && (*previous == request::State::SAVED || *previous == request::State::FAILED
                   || *previous == request::State::INTERRUPTED)) return;
  auto record = [&](request::State state) {
    const std::shared_lock config_lock(present_restore_configuration.mutex);
    if (!present_restore_configuration.global_writable) return false;
    const auto value = request::Receipt(*parsed, state);
    configuration::Set(nullptr, kConfigSection, request::RESULT_KEY, value.c_str());
    return ReadPresentRestoreRaw(request::RESULT_KEY) == value;
  };
  if (pending.id != parsed->id) {
    pending = {.id = parsed->id, .first_seen_ns = now};
  }
  // An interrupted transaction is not safe to replay over later game edits.
  if (previous == request::State::APPLYING && !pending.completion) {
    if (record(request::State::INTERRUPTED)) {
      Log(reshade::log::level::warning, "NNM profile request was interrupted; select it again to retry.");
    }
    return;
  }
  if (pending.completion) {
    if (!pending.completion->has_value() || profile_ui::Busy() || FgConfigurationPending()) return;
    if (profile_ui::dirty && !profile_ui::save_failed) return;
    const bool saved = pending.completion->value() && !profile_ui::save_failed;
    if (record(saved ? request::State::SAVED : request::State::FAILED)) {
      Log(saved ? reshade::log::level::info : reshade::log::level::warning,
          saved ? "NNM profile request saved by the runtime."
                : "NNM profile request failed: " + profile_ui::notice);
      pending.completion.reset();
    }
    return;
  }
  if (!runtime || !profile_ui::loaded) return;
  if ((!profile_ui::writable || profile_ui::save_failed) && !profile_ui::Busy()) {
    record(request::State::FAILED);
    return;
  }
  const auto output = MatchRuntimeOutput(runtime);
  const auto window = ReadFrameGenerationWindow(runtime, output, now);
  const auto evidence = ReadPipelineEvidence(runtime, window.actual);
  const bool busy = FgConfigurationPending() || profile_ui::Resetting()
      || profile_ui::reset.recovery_failed || profile_ui::Busy() || profile_ui::first_install.pending
      || profile_ui::dirty || profile_ui::pending_action != profile_ui::Action::NONE
      || (profile_ui::interaction_busy && profile_ui::interaction_busy());
  if (!request::Ready(static_cast<bool>(SceneOutput(runtime)),
                      evidence.adapter != pipeline_preset::Adapter::UNKNOWN, busy,
                      evidence.availability, now - pending.first_seen_ns)) return;
  const int slot = request::OfficialSlot(parsed->goal);
  if (profile_ui::state.selected != profile_ui::data::SLOT_IDS[slot]) {
    // The saved selection may have been superseded before this game first
    // acquired a usable output. Do not switch back to a stale request.
    record(request::State::INTERRUPTED);
    return;
  }
  if (!record(request::State::APPLYING)) return;
  auto completion = std::make_shared<std::optional<bool>>();
  pending.completion = completion;
  // This is exactly the ordinary profile transaction, including the saved
  // per-slot overrides and a new capability snapshot for official defaults.
  if (!profile_ui::Request(profile_ui::Action::SWITCH, slot, runtime,
                           [completion](bool ok) { *completion = ok; })) {
    *completion = false;
  }
}
