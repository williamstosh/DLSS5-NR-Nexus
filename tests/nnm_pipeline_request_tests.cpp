// SPDX-License-Identifier: MIT
#include "nnm_pipeline_request.hpp"

#include <cstdlib>
#include <iostream>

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
  std::cout << "16/16 pipeline request contract tests passed\n";
}
