/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <hdr/external.hpp>
#include <cassert>
#include <iostream>

int main() {
  using namespace renodx::addons::dlss5::hdr::external;
  static_assert(Identify("RenoFXHDRToolkit.fx", "RenoFX") == Effect::RENOFX);
  static_assert(Identify("RenoFXHDRToolkit.fx", "RenoFXOutput") == Effect::RENOFX_OUTPUT);
  static_assert(Identify("RenoFXHDRToolkit.fx", "RenoFXAnalysis") == Effect::NONE);
  static_assert(Identify("lilium__hdr_and_sdr_analysis.fx", "lilium__hdr_and_sdr_analysis") == Effect::NONE);
  static_assert(Identify("lilium__inverse_tone_mapping.fx", "lilium__inverse_tone_mapping") == Effect::LILIUM);
  static_assert(Identify("lilium__map_sdr_into_hdr.fx", "lilium__map_SDR_into_HDR") == Effect::LILIUM);
  static_assert(Identify("AdvancedAutoHDR.fx", "AdvancedAutoHDR") == Effect::PUMBO);
  static_assert(Resolve(Effect::RENOFX, Surface::UNORM10, 5) == Encoding::PQ);
  static_assert(Resolve(Effect::RENOFX, Surface::FLOAT16, 6) == Encoding::SCRGB);
  static_assert(Resolve(Effect::RENOFX, Surface::UNORM8, 6) == Encoding::NONE);
  static_assert(Resolve(Effect::RENOFX, Surface::UNORM8, 3) == Encoding::GAMMA22);
  static_assert(Resolve(Effect::RENOFX, Surface::UNORM10, 0) == Encoding::NONE);
  static_assert(Resolve(Effect::RENOFX, Surface::UNORM10, 5, true) == Encoding::NONE);
  static_assert(Resolve(Effect::RENOFX_OUTPUT, Surface::UNORM10, 5, true) == Encoding::PQ);
  static_assert(Resolve(Effect::RENOFX_OUTPUT, Surface::UNORM10, 5, false) == Encoding::NONE);
  static_assert(Resolve(Effect::RENOFX_OUTPUT, Surface::UNORM10, 5, true, 2) == Encoding::NONE);
  static_assert(Resolve(Effect::PUMBO, Surface::UNORM10, 2) == Encoding::PQ);
  static_assert(Resolve(Effect::PUMBO, Surface::FLOAT16, 1) == Encoding::SCRGB);
  static_assert(Resolve(Effect::PUMBO, Surface::UNORM8, 1) == Encoding::NONE);
  static_assert(Resolve(Effect::PUMBO, Surface::UNORM10, 3) == Encoding::NONE);
  static_assert(Resolve(Effect::LILIUM, Surface::UNORM10, 3) == Encoding::PQ);
  static_assert(Resolve(Effect::LILIUM, Surface::UNORM8, 3) == Encoding::NONE);
  static_assert(Resolve(Effect::LILIUM, Surface::FLOAT16, 2) == Encoding::SCRGB);
  static_assert(Resolve(Effect::LILIUM, Surface::FLOAT16, 254) == Encoding::NONE);

  static_assert(Resolve(Effect::RENOFX, Surface::FLOAT16, 1) == Encoding::LINEAR_SDR);
  static_assert(Resolve(Effect::RENOFX, Surface::FLOAT16, 2) == Encoding::SDR);
  static_assert(Resolve(Effect::RENOFX, Surface::FLOAT16, 4) == Encoding::BT1886);
  static_assert(Identify("RenoFXHDRtoSDRCompatibilitySandwich.fx", "RenoFXHDRtoSDR") == Effect::SANDWICH_BEFORE);
  static_assert(Identify("RenoFXHDRtoSDRCompatibilitySandwich.fx", "RenoFXSDRtoHDR") == Effect::SANDWICH_AFTER);
  Receipt sandwich{.encoding = Encoding::SCRGB};
  Apply(&sandwich, Effect::SANDWICH_BEFORE, Encoding::SCRGB);
  Apply(&sandwich, Effect::RENOFX, Encoding::SDR);
  assert(sandwich.encoding == Encoding::UNCONFIRMED);
  Apply(&sandwich, Effect::SANDWICH_AFTER, Encoding::SCRGB);
  assert(sandwich.encoding == Encoding::SCRGB);
  Apply(&sandwich, Effect::SANDWICH_AFTER, Encoding::SCRGB);
  assert(sandwich.encoding == Encoding::UNCONFIRMED);
  Receipt final_sdr{.encoding = Encoding::SDR};
  Apply(&final_sdr, Effect::NONE, Encoding::NONE);
  assert(final_sdr.encoding == Encoding::UNCONFIRMED);
  Apply(&final_sdr, Effect::RENOFX, Encoding::LINEAR_SDR);
  assert(IsSdr(final_sdr.encoding));
  static_assert(NextPresentOrdinal(5, 6));
  static_assert(!NextPresentOrdinal(5, 5) && !NextPresentOrdinal(5, 7));
  static_assert(NextPresentOrdinal(UINT32_MAX, 0));
  int first{}, second{};
  const Source a{&first, 11}, b{&second, 11}, c{&first, 12};
  auto* runtime = reinterpret_cast<reshade::api::effect_runtime*>(&first);
  auto* commands = reinterpret_cast<reshade::api::command_list*>(&second);
  observations.frames.emplace(runtime, Receipt{.source = a, .commands = commands, .encoding = Encoding::LINEAR_SDR, .complete = true});
  assert(CompletedSdr(runtime, a, commands) && !CompletedSdr(runtime, b, commands) && !CompletedSdr(runtime, a, nullptr));
  assert(Consume(a) == Encoding::LINEAR_SDR && !CompletedSdr(runtime, a, commands));
  observations.frames.emplace(runtime, Receipt{.source = a, .encoding = Encoding::PQ, .complete = true});
  assert(Consume(b) == Encoding::NONE);
  assert(Consume(c) == Encoding::NONE);
  assert(Peek(a) == Encoding::PQ && Peek(b) == Encoding::NONE);
  bool deferred = false;
  assert(ConsumeUnless(a, [](Encoding signal) { return signal == Encoding::PQ; }, &deferred) == Encoding::PQ && deferred);
  // Native same-domain fallback must consume the very same completed receipt.
  assert(Peek(a) == Encoding::PQ && Consume(a) == Encoding::PQ);
  observations.frames.emplace(runtime, Receipt{.source = a, .encoding = Encoding::SCRGB, .complete = true});
  assert(ConsumeUnless(a, [](Encoding signal) { return signal == Encoding::PQ; }, &deferred) == Encoding::SCRGB && !deferred);
  assert(Peek(a) == Encoding::NONE);
  // No external signal still allows the declared native source to defer.
  assert(ConsumeUnless(a, [](Encoding signal) { return signal == Encoding::NONE; }, &deferred) == Encoding::NONE && deferred);
  assert(Consume(a) == Encoding::NONE);
  observations.frames.emplace(runtime, Receipt{.source = a, .encoding = Encoding::PQ, .complete = false});
  assert(Consume(a) == Encoding::NONE);
  observations.frames.emplace(runtime, Receipt{.source = a, .encoding = Encoding::SCRGB, .complete = true});
  Forget(runtime);
  assert(Consume(a) == Encoding::NONE);
  std::cout << "HDR effect declaration and resource receipts: passed\n";
}
