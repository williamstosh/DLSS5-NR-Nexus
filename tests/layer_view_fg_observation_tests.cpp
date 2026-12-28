/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include "../ui/layer_view_owned_dx12.hpp"

#include <cassert>

namespace lv = renodx::addons::dlss5::ui::layer_view;

int main() {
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
  lv::ForgetConsumed(5);
  lv::SetDetailsWanted(false);
  lv::SetRequest({});
}
