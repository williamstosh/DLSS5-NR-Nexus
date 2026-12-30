/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#include "../ui/layer_view_capture_vk.hpp"
#include "../ui/layer_view_capture_submission.hpp"
#include "../ui/layer_view_owned_dx12.hpp"
#include <deps/imgui/imgui.h>
#include "../ui/layer_view_gui.hpp"
#include "vulkan_test_api_stubs.hpp"

#include <cassert>
#include <cstdio>

namespace lv = renodx::addons::dlss5::ui::layer_view;

void CheckFinalVkGuiRetirement() {
  namespace api = reshade::api;
  struct Device final : nr::test::vk::DeviceApiStubs {
    uint64_t completed = 0;
    uint64_t get_native() const override { return 7; }
    uint64_t get_completed_fence_value(api::fence fence) const override {
      assert(fence.handle == 9);
      return completed;
    }
  } device;
  struct Queue final : api::command_queue {
    api::device* owner = nullptr;
    uint64_t signaled = 0;
    uint64_t get_native() const override { return 8; }
    void get_private_data(const uint8_t*, uint64_t*) const override {}
    void set_private_data(const uint8_t*, uint64_t) override {}
    api::device* get_device() override { return owner; }
    api::command_queue_type get_type() const override { return api::command_queue_type::graphics; }
    api::command_list* get_immediate_command_list() override { return nullptr; }
    void wait_idle() const override { assert(false); }
    void flush_immediate_command_list() const override { assert(false); }
    void begin_debug_event(const char*, const float*) override {}
    void end_debug_event() override {}
    void insert_debug_marker(const char*, const float*) override {}
    bool wait(api::fence, uint64_t) override { assert(false); return false; }
    bool signal(api::fence fence, uint64_t value) override {
      assert(fence.handle == 9 && value > signaled);
      signaled = value;
      return true;
    }
    uint64_t get_timestamp_frequency() const override { return 0; }
  } queue;
  struct Swapchain final : api::swapchain {
    api::device* owner = nullptr;
    uint64_t get_native() const override { return 10; }
    void get_private_data(const uint8_t*, uint64_t*) const override {}
    void set_private_data(const uint8_t*, uint64_t) override {}
    api::device* get_device() override { return owner; }
    void* get_hwnd() const override { return nullptr; }
    api::resource get_back_buffer(uint32_t) override { return {}; }
    uint32_t get_back_buffer_count() const override { return 1; }
    uint32_t get_current_back_buffer_index() const override { return 0; }
    bool check_color_space_support(api::color_space) const override { return false; }
    api::color_space get_color_space() const override { return api::color_space::unknown; }
  } swapchain;
  queue.owner = swapchain.owner = &device;

  const auto window = reinterpret_cast<HWND>(uintptr_t{11});
  const auto runtime = reinterpret_cast<api::effect_runtime*>(uintptr_t{12});
  lv::AttachFinalVkWindow(window);
  lv::SetRequest({.consumer = lv::Reader::FG, .mode = lv::Mode::MOTION});
  const auto request = lv::GetRequest();
  const auto make_read = [](uint64_t frame_serial, bool pending, uint64_t completion, const lv::Request& frame_request) {
    return lv::GuiRead{
        .preview = std::make_shared<lv::Preview>(lv::Preview{
            .details = {.consumer = frame_request.consumer, .sequence = frame_serial, .frame_serial = frame_serial},
            .request = frame_request}),
        .vk_imported = std::make_shared<lv::GuiImportedVk>(), .view = {frame_serial},
        .pending = pending, .completion = completion};
  };

  auto& surface = lv::gui_surfaces[runtime];
  surface.device = &device;
  surface.queue = &queue;
  surface.swapchain = swapchain.get_native();
  surface.fence = {9};
  surface.next_value = 1;
  surface.final_vk = window;
  surface.reads.push_back(make_read(100, false, 1, request));
  const std::weak_ptr<lv::GuiImportedVk> first_lease = surface.reads.front().vk_imported;
  surface.reads.push_back(make_read(101, true, 0, request));
  surface.current = surface.reads.back().preview.get();
  lv::gui_work.store(true);
  // DrawGui's early poll still sees no completed read. The older read only
  // becomes complete immediately before FinishGui; the new one is in flight.
  lv::PublishCompletedFinalVk(surface, request);
  assert(!lv::ReadFinalVkImage(window, request, device.get_native()));
  device.completed = 1;
  lv::FinishGui(&queue, &swapchain);
  auto image = lv::ReadFinalVkImage(window, request, device.get_native());
  assert(image && image->preview->details.frame_serial == 100 && image->completion == 1);
  assert(queue.signaled == 2 && surface.reads.size() == 1 && surface.reads.front().completion == 2);
  assert(surface.published_serial == 100 && !first_lease.expired());
  image.reset();
  device.completed = 2;
  lv::FinishGui(&queue, &swapchain);
  image = lv::ReadFinalVkImage(window, request, device.get_native());
  assert(image && image->preview->details.frame_serial == 101 && image->completion == 2);
  assert(surface.published_serial == 101 && first_lease.expired());
  image.reset();

  // A changed generation cannot publish a completed old-generation read.
  lv::SetRequest({.consumer = lv::Reader::FG, .mode = lv::Mode::DEPTH});
  const auto next_request = lv::GetRequest();
  surface.reads.push_back(make_read(102, false, 2, request));
  lv::FinishGui(&queue, &swapchain);
  assert(surface.published_serial == 101 && surface.reads.empty());
  assert(!lv::ReadFinalVkImage(window, next_request, device.get_native()));
  lv::SetRequest({});
  surface.reads.push_back(make_read(103, false, 2, lv::GetRequest()));
  lv::FinishGui(&queue, &swapchain);
  assert(!lv::gui_surfaces.contains(runtime) && !lv::gui_work.load());
  assert(!lv::ReadFinalVkImage(window, lv::GetRequest(), device.get_native()));
  lv::DetachFinalVkWindow(window);
  std::puts("PASS final Vulkan GUI completed-read publication before retirement");
}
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
  // Only the accepted private host ring may supply this retirement; a
  // borrowed/foreign list, wrong queue and unsubmitted recording cannot.
  int owner{}, foreign{};
  lv::ImmediateCaptureRetirement immediate{.owner = &owner, .queue = 7, .command = 11};
  immediate.Observe(&owner, 7, 11, true);
  assert(!immediate.reused);
  immediate.Observe(&foreign, 7, 12, true);
  immediate.Observe(&owner, 8, 12, true);
  immediate.Observe(&owner, 7, 12, false);
  assert(!immediate.departed);
  immediate.Observe(&owner, 7, 12, true);
  assert(immediate.departed && !immediate.reused);
  immediate.Observe(&owner, 7, 11, false);
  assert(!immediate.reused);
  immediate.Observe(&owner, 7, 11, true);
  assert(immediate.reused);
  // Several host/GUI flushes may return to the same native buffer before
  // the next NR capture. Its exact accepted fence provides real retirement
  // independently of observing a handle departure at the next frame.
  const auto device = reinterpret_cast<VkDevice>(uintptr_t{2});
  const auto fence = reinterpret_cast<VkFence>(uintptr_t{3});
  static VkResult vk_status = VK_NOT_READY;
  const auto status = +[](VkDevice device, VkFence fence) -> VkResult {
    assert(device == reinterpret_cast<VkDevice>(uintptr_t{2}));
    assert(fence == reinterpret_cast<VkFence>(uintptr_t{3}));
    return vk_status;
  };
  lv::ImmediateCaptureRetirement exact{.owner = &owner, .queue = 7, .command = 11};
  exact.Submitted(&foreign, 7, 11, device, fence, status);
  exact.Submitted(&owner, 8, 11, device, fence, status);
  exact.Submitted(&owner, 7, 12, device, fence, status);
  assert(!exact.fence && !exact.Complete());
  exact.Submitted(&owner, 7, 11, device, fence, status);
  assert(!exact.Complete());
  vk_status = VK_SUCCESS;
  assert(exact.Complete());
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
  struct HistoryFence final : ID3D12Fence {
    ULONG references = 1;
    UINT64 completed = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() override { return --references; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return completed; }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Signal(UINT64) override { return E_NOTIMPL; }
  } queue_fence, foreign_fence;
  lv::OwnedGuideCapture::Completion accepted_owner;
  accepted_owner.fence = &queue_fence;
  assert(!accepted_owner.Ordered(reinterpret_cast<uintptr_t>(&queue_fence)));
  accepted_owner.submitted = true;
  accepted_owner.value = 5;
  assert(!accepted_owner.Ordered(reinterpret_cast<uintptr_t>(&queue_fence)));
  accepted_owner.accepted = true;
  assert(accepted_owner.Ordered(reinterpret_cast<uintptr_t>(&queue_fence)));
  assert(!accepted_owner.Ordered(reinterpret_cast<uintptr_t>(&foreign_fence)));
  assert(queue_fence.completed == 0); // no CPU wait or external GUI completion claimed
  namespace tracker = renodx::addons::dlss5::submission;
  recording->list = 0xA5141; recording->generation = 3;
  recording->submitted = true;
  auto& generation = tracker::tracked_lists[recording->list].generations[recording->generation];
  generation.open = false;
  generation.submissions.push_back({.pending = false, .healthy_native_forward = true,
      .fence = renodx::addons::dlss5::FenceRef(&queue_fence), .value = 3});
  assert(!ready(0)); // external GUI still needs completed GPU output
  assert(lv::RecordingReadable(recording, &queue_fence)); // same ordered private queue
  assert(!lv::RecordingReadable(recording, &foreign_fence));
  generation.submissions.front().pending = true;
  assert(!lv::RecordingReadable(recording, &queue_fence));
  generation.submissions.front().pending = false;
  generation.submissions.front().healthy_native_forward = false;
  assert(!lv::RecordingReadable(recording, &queue_fence));
  generation.submissions.front().healthy_native_forward = true;
  queue_fence.completed = 3;
  assert(ready(0) && lv::RecordingReadable(recording, &foreign_fence));
  tracker::tracked_lists.erase(recording->list);
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr int dev = 1;
#else
  constexpr int dev = 0;
#endif
  CheckFinalVkGuiRetirement();
  std::printf("PASS layer-view-consumed evidence=CPU dev=%d\n", dev);
}
