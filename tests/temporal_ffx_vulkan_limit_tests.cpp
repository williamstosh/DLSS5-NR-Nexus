/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../temporal/vk_sdk_native.hpp"

#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
namespace sdk = renodx::addons::dlss5::temporal_backend::vulkan::sdk;
namespace vk = renodx::addons::dlss5::temporal_backend::vulkan;

uint32_t driver_calls = 0;
VkResult next_result = VK_SUCCESS;

VKAPI_ATTR VkResult VKAPI_CALL DriverPresent(VkQueue, const VkPresentInfoKHR*) {
  ++driver_calls;
  return next_result;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DeviceProc(VkDevice, const char* name) {
  return std::strcmp(name, "vkQueuePresentKHR") == 0
      ? reinterpret_cast<PFN_vkVoidFunction>(DriverPresent) : nullptr;
}

void Check(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}

void CheckPrivateSdkEvents(const vk::Device& device) {
  sdk::WindowWork first(device), second(device);
  const auto create = [](sdk::WindowWork& work, LPCTSTR name, BOOL initially_signaled) {
    const sdk::WindowWorkScope scoped(&work);
    VkSwapchainKHR native = VK_NULL_HANDLE;
    auto* previous = std::exchange(sdk::created_native, &native);
    std::unique_ptr<void, decltype(&CloseHandle)> event(CreateEvent(nullptr, FALSE, initially_signaled, name), CloseHandle);
    sdk::created_native = previous;
    Check(event != nullptr, "private SDK event creation failed");
    return event;
  };
  for (const auto* name : {TEXT("PresentEvent"), TEXT("InterpolationEvent"), TEXT("PacerEvent")}) {
    const bool initially_signaled = std::basic_string_view(name) == TEXT("InterpolationEvent");
    const auto a = create(first, name, initially_signaled);
    const auto b = create(second, name, initially_signaled);
    if (std::basic_string_view(name) == TEXT("PresentEvent")) {
      Check(first.sdk_present_event == a.get() && second.sdk_present_event == b.get(),
            "each owner keeps its own publication event");
    }
    const auto initial = (initially_signaled ? WAIT_OBJECT_0 : WAIT_TIMEOUT);
    Check(WaitForSingleObject(a.get(), 0) == initial && WaitForSingleObject(b.get(), 0) == initial,
          "both owners receive the SDK's initial event state");
    Check(SetEvent(a.get()) && WaitForSingleObject(b.get(), 0) == WAIT_TIMEOUT
              && WaitForSingleObject(a.get(), 0) == WAIT_OBJECT_0 && WaitForSingleObject(a.get(), 0) == WAIT_TIMEOUT,
          "one owner's auto-reset event cannot release another owner");
  }
}
}  // namespace

int main() {
  try {
    uintptr_t ids[4]{};
    const vk::Device device{.device = reinterpret_cast<VkDevice>(&ids[0]), .device_proc = DeviceProc,
                            .game_queue = reinterpret_cast<VkQueue>(&ids[1])};
    CheckPrivateSdkEvents(device);
    auto owned = reinterpret_cast<VkSwapchainKHR>(&ids[2]);
    auto foreign = reinterpret_cast<VkSwapchainKHR>(&ids[3]);
    sdk::Register(device);
    auto work = std::make_shared<sdk::WindowWork>(device);
    sdk::RegisterWindow(owned, work);
    work->output_limit.Configure(10);
    uint32_t index = 0;
    VkPresentInfoKHR request{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1,
                             .pSwapchains = &owned, .pImageIndices = &index};
    const auto present = [&] { return vkQueuePresentKHR(device.game_queue, &request); };
    Check(work->output_limit.Read().target_fps == 10 && !work->output_limit.Read().executing,
          "setting a cap binds the target before any physical acceptance");
    next_result = VK_ERROR_OUT_OF_DATE_KHR;
    Check(present() == VK_ERROR_OUT_OF_DATE_KHR && !work->output_limit.Read().executing,
          "a rejected first physical attempt cannot establish an active cap");
    next_result = VK_SUCCESS;
    Check(present() == VK_SUCCESS && work->output_limit.Read().executing, "owned physical B executes the cap");

    request.pSwapchains = &foreign;
    Check(present() == VK_SUCCESS && work->output_limit.Read().software_waits == 0, "unregistered physical chain is untouched");
    request.pSwapchains = &owned;
    next_result = VK_ERROR_OUT_OF_DATE_KHR;
    Check(present() == VK_ERROR_OUT_OF_DATE_KHR && work->output_limit.Read().software_waits == 0,
          "failed physical attempt does not consume budget");
    next_result = VK_SUBOPTIMAL_KHR;
    Check(present() == VK_SUBOPTIMAL_KHR && work->output_limit.Read().software_waits == 0,
          "retry can use the turn already waited out");

    // The composed I and B both traverse the same physical hook. A native
    // call with no compositor callback still takes its own budget turn.
    uint32_t completed_i = 0;
    sdk::native_present = {.context = &completed_i, .swapchain = owned,
        .completed = +[](void* context, bool generated, VkResult result) noexcept {
          if (generated && result == VK_SUCCESS) ++*static_cast<uint32_t*>(context);
        }, .generated = true};
    next_result = VK_SUCCESS;
    Check(present() == VK_SUCCESS && completed_i == 1 && work->output_limit.Read().software_waits == 1,
          "composed I spends one physical turn");
    work->output_limit.Configure(0);
    Check(present() == VK_SUCCESS && !work->output_limit.Read().executing
              && work->output_limit.Read().target_fps == 0
              && work->output_limit.Read().software_waits == 0 && driver_calls == 7,
          "zero cap restores unpaced owner calls without dropping any call");
    work->output_limit.Configure(20);
    next_result = VK_ERROR_OUT_OF_DATE_KHR;
    Check(present() == VK_ERROR_OUT_OF_DATE_KHR && work->output_limit.Read().target_fps == 20
              && !work->output_limit.Read().executing && work->output_limit.Read().software_waits == 0,
          "a newly bound cap has no inherited execution status after a rejected attempt");
    next_result = VK_SUCCESS;
    Check(present() == VK_SUCCESS && work->output_limit.Read().executing
              && work->output_limit.Read().software_waits == 0 && driver_calls == 9,
          "the accepted retry starts the new cap without old debt");
    sdk::UnregisterWindow(owned);
    sdk::Unregister(device.device);
    std::cout << "PASS ffx Vulkan output limit evidence=MOCK calls=9 owned_i=1\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
