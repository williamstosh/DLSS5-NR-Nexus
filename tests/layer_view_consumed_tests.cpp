/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include "../ui/layer_view_capture_vk.hpp"
#include "../ui/layer_view_capture_submission.hpp"

#include <cassert>
#include <cstdio>

namespace lv = renodx::addons::dlss5::ui::layer_view;

int main() {
  assert(lv::GetRequest().mode == lv::Mode::OFF);
  lv::SetDetailsWanted(true);
  assert(lv::ObserveWanted(lv::Reader::NR));
  assert(!lv::Wanted(lv::Reader::NR));
  lv::CaptureDx12 dx12;
  lv::CaptureDx11 dx11;
  lv::CaptureVk vk;
  // Off exits without touching device/list/input handles.
  assert(!dx12.Record(nullptr, {}, {}, {}, {}, {}, {}));
  assert(!dx11.Record(nullptr, {}, {}, nullptr, nullptr, nullptr, nullptr, 0));
  assert(!vk.Record(nullptr, {}, {}, {}, {}, {}));
  lv::SetDetailsWanted(false);
  lv::SetRequest({.consumer = lv::Reader::FG, .mode = lv::Mode::MOTION, .opacity = 0.5f});
  const auto request = lv::GetRequest();
  assert(lv::Wanted(lv::Reader::FG) && !lv::Wanted(lv::Reader::NR));
  lv::SetRequest(request);
  assert(lv::GetRequest().generation == request.generation);

  lv::Details frame{.consumer = lv::Reader::FG, .device = 7, .epoch = 2, .sequence = 11,
      .motion = {.resource = 9, .region = {.width = 1920, .height = 1080}, .origin = lv::Origin::GAME}};
  lv::StampDetails(frame);
  lv::PublishDetails(frame);
  assert(lv::ReadDetails(lv::Reader::FG)->frame_serial == frame.frame_serial);
  assert(lv::ReadDetails(lv::Reader::FG)->motion.origin == lv::Origin::GAME);
  auto lease = std::make_shared<int>(42);
  const std::weak_ptr<int> tracked = lease;
  auto complete = std::make_shared<bool>(false);
  lv::PublishPreview(std::make_shared<lv::Preview>(lv::Preview{.details = frame, .request = request,
      .width = 768, .height = 432, .resource = 15, .lease = lease,
      .ready = [complete](uintptr_t queue) { return *complete || queue == 99; }}));
  lease.reset();
  assert(!tracked.expired());
  assert(!lv::ReadPreview(lv::Reader::FG, 8, 99));
  assert(!lv::ReadPreview(lv::Reader::FG, 7, 0));
  auto presentation = lv::ReadPreview(lv::Reader::FG, 7, 99);
  assert(presentation && presentation->resource == 15);
  *complete = true;
  assert(lv::ReadPreview(lv::Reader::FG, 7, 0));
  assert(!lv::ReadPreview(lv::Reader::NR, 7, 99));
  lv::SetRequest({.consumer = lv::Reader::FG, .mode = lv::Mode::MOTION, .opacity = 1.f});
  assert(lv::GetRequest().generation != request.generation);
  assert(!lv::ReadPreview(lv::Reader::FG, 7, 99));
  lv::ForgetConsumed(7);
  assert(!lv::ReadDetails(lv::Reader::FG));
  assert(!tracked.expired()); // in-flight GUI read owns its independent lease
  presentation.reset();
  assert(tracked.expired());

  assert((lv::PreviewExtent(3840, 2160) == std::array<uint32_t, 2>{768, 432}));
  assert((lv::PreviewExtent(320, 240) == std::array<uint32_t, 2>{320, 240}));
  assert(lv::FloatView(DXGI_FORMAT_R24G8_TYPELESS, true) == DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
  assert(lv::FloatView(DXGI_FORMAT_D24_UNORM_S8_UINT, true) == DXGI_FORMAT_UNKNOWN);
  assert(lv::ConsumedVkViewFormat(VK_FORMAT_R16G16_SNORM, reshade::api::format::r16g16_unorm)
      == reshade::api::format::r16g16_snorm);
  lv::SetRequest({});
  assert(!lv::Wanted(lv::Reader::FG));
  // Bridge owns and discards its private list directly. It has a positive
  // queue completion receipt, but it need not install a game Close detour.
  auto recording = std::make_shared<renodx::addons::dlss5::submission::RecordingStatus>();
  auto [ready, retired] = lv::RecordingProof(recording);
  assert(!ready(0));
  recording->submitted = true;
  recording->completed_healthy = true;
  recording->completed_submission_count = 1;
  assert(!ready(0));  // still replayable
  recording->closed = true;
  recording->close_reason = renodx::addons::dlss5::submission::CloseReason::kOwnerDiscarded;
  assert(!recording->commands_closed && ready(0));
  recording->completed_healthy = false;
  assert(!ready(0)); // no actual completion
  recording->submitted = false;
  assert(!ready(0));
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr int dev = 1;
#else
  constexpr int dev = 0;
#endif
  std::printf("PASS layer-view-consumed evidence=CPU dev=%d\n", dev);
}
