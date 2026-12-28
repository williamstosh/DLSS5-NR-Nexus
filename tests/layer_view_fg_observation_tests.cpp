/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include "../ui/layer_view_owned_dx12.hpp"
#include "../temporal_fg_api.hpp"

#include <cassert>
#include <cstdio>

namespace lv = renodx::addons::dlss5::ui::layer_view;
namespace tb = renodx::addons::dlss5::temporal_backend;
struct CallbackTrace {
  bool enabled = false;
  unsigned recorded = 0, submitted = 0, accepted = 0, discarded = 0;
  uint64_t value = 0;
} trace;
void* Observe(tb::FgGuideEventDx12 event, const tb::FgGuideObservationDx12* frame, void* cookie, uint64_t value) noexcept {
  using E = tb::FgGuideEventDx12;
  switch (event) {
    case E::QUERY: return trace.enabled ? &trace : nullptr;
    case E::RECORD: assert(frame && frame->sequence == 83); ++trace.recorded; return &trace;
    case E::SUBMITTED: assert(cookie == &trace); ++trace.submitted; trace.value = value; break;
    case E::ACCEPTED: assert(cookie == &trace && trace.value == 77); ++trace.accepted; break;
    case E::DISCARD: assert(cookie == &trace); ++trace.discarded; break;
  }
  return nullptr;
}


int main() {
  assert(!tb::FgGuideTicketDx12::Wanted());
  tb::fg_guide_observer.store(Observe);
  assert(!tb::FgGuideTicketDx12::Wanted());
  trace.enabled = true;
  assert(tb::FgGuideTicketDx12::Wanted());
  {
    tb::FgGuideTicketDx12 failed;
    failed.Record({.sequence = 83});
  }
  assert(trace.recorded == 1 && trace.discarded == 1 && !trace.accepted);
  {
    tb::FgGuideTicketDx12 accepted;
    accepted.Record({.sequence = 83});
    accepted.Submitted(77);
    accepted.Accept();
  }
  assert(trace.recorded == 2 && trace.submitted == 1 && trace.accepted == 1 && trace.discarded == 2);
  tb::fg_guide_observer.store(nullptr);

  lv::CaptureDx12 capture;
  lv::OwnedGuideCapture staged;
  lv::Details details{.consumer = lv::Reader::FG, .device = 5, .context = 7, .epoch = 11, .sequence = 12,
      .motion = {.resource = 15}, .depth = {.resource = 16}};
  lv::SetRequest({});
  staged.Record(capture, nullptr, details, {}, {}, {}, nullptr);
  assert(staged.details.frame_serial == 0);
  lv::SetDetailsWanted(true);
  staged.Record(capture, nullptr, details, {}, {}, {}, nullptr);
  assert(staged.details.frame_serial != 0);
  assert(!lv::ReadDetails(lv::Reader::FG)); // prepared does not mean accepted
  staged.Abandon();
  assert(!lv::ReadDetails(lv::Reader::FG));
  staged.Record(capture, nullptr, details, {}, {}, {}, nullptr);
  staged.Accept(true);
  assert(lv::ReadDetails(lv::Reader::FG)->motion.resource == 15);
  assert(lv::ReadDetails(lv::Reader::FG)->reset);
  lv::SetRequest({.consumer = lv::Reader::FG, .mode = lv::Mode::MOTION});
  auto proof = std::make_shared<int>(1);
  auto weak = std::weak_ptr<int>(proof);
  lv::PublishPreview(std::make_shared<lv::Preview>(lv::Preview{.details = details, .request = lv::GetRequest(),
      .width = 64, .height = 64, .resource = 21, .lease = proof, .ready = [](uintptr_t) {return true;}}));
  proof.reset();
  auto gui = lv::ReadPreview(lv::Reader::FG, 5);
  assert(gui && gui->resource == 21);
  lv::PublishColorOnlyDx12(5, 9, nullptr, 13, 14, false, 3840, 2160);
  const auto latest = lv::ReadDetails(lv::Reader::FG);
  assert(latest && latest->color_only && !latest->motion.resource && !latest->depth.resource && latest->output_width == 3840);
  assert(!lv::ReadPreview(lv::Reader::FG, 5));
  assert(!weak.expired());
  gui.reset();
  assert(weak.expired());
  lv::PublishPreview(std::make_shared<lv::Preview>(lv::Preview{.details = details, .request = lv::GetRequest(), .resource = 22}));
  assert(!lv::ReadPreview(lv::Reader::FG, 5)); // delayed old guided preview cannot override color-only receipt
  lv::PublishDetails(details); // subsequent actual guided consumer can display again
  lv::PublishPreview(std::make_shared<lv::Preview>(lv::Preview{.details = details, .request = lv::GetRequest(), .resource = 23}));
  assert(lv::ReadPreview(lv::Reader::FG, 5)->resource == 23);
  // A Dx12 consumer may deliver an independently owned preview to the
  // actual Vulkan presentation device, never to an unrelated Vulkan device.
  lv::PublishPreview(std::make_shared<lv::Preview>(lv::Preview{.details = details, .request = lv::GetRequest(), .resource = 24,
      .vk_device = 99, .vk_import = [](reshade::api::device*, reshade::api::command_queue*,
          reshade::api::resource*, reshade::api::resource_view*) { return true; }}));
  assert(!lv::ReadPreview(lv::Reader::FG, 100));
  const auto vk = lv::ReadPreview(lv::Reader::FG, 99);
  assert(vk && vk->resource == 24 && vk->vk_import(nullptr, nullptr, nullptr, nullptr));
  lv::ForgetConsumed(5);
  assert(!lv::ReadPreview(lv::Reader::FG, 99));
  lv::SetDetailsWanted(false);
  lv::SetRequest({});
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr int dev = 1;
#else
  constexpr int dev = 0;
#endif
  std::printf("PASS layer-view-fg-observation evidence=CPU dev=%d\n", dev);
}
