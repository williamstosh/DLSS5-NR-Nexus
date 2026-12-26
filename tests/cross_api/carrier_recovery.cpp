/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Test fixture only. There is no command listener in the product.
#if !defined(NR_NEXUS_TEST_CARRIER_RECOVERY) || !defined(NR_NEXUS_DEV_CONTROL) || !defined(_WIN64)
#error This probe is only for the isolated x64 DEV recovery fixture.
#endif

#include <windows.h>
#include <reshade.hpp>

#include <atomic>
#include <format>
#include <memory>
#include <string>
#include <string_view>

#include "../../bridge/identity.hpp"

namespace {
namespace bridge = renodx::addons::dlss5::bridge;
namespace api = reshade::api;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
std::atomic_flag fired{};

std::wstring Environment(const wchar_t* key) {
  const auto size = GetEnvironmentVariableW(key, nullptr, 0);
  if (!size || size > 32767) return {};
  std::wstring value(size, L'\0');
  if (GetEnvironmentVariableW(key, value.data(), size) != size - 1) return {};
  value.pop_back();
  return value;
}

uint64_t Creation(HANDLE process, const std::wstring& expected) {
  std::wstring path(32768, L'\0');
  DWORD size = static_cast<DWORD>(path.size());
  FILETIME created{}, exit{}, kernel{}, user{};
  if (!QueryFullProcessImageNameW(process, 0, path.data(), &size)
      || CompareStringOrdinal(path.data(), static_cast<int>(size), expected.c_str(), -1, TRUE) != CSTR_EQUAL
      || !GetProcessTimes(process, &created, &exit, &kernel, &user)) return 0;
  return (uint64_t{created.dwHighDateTime} << 32) | created.dwLowDateTime;
}

struct Request {
  Handle source{nullptr, CloseHandle};
  std::wstring key;
  bool abrupt = false;
};

Request Bind(const bridge::SourceIdentity& frame) {
  const auto id = Environment(L"NR_NEXUS_FIXTURE_RECOVERY_ID");
  const auto root = Environment(L"NR_NEXUS_FIXTURE_RECOVERY_ROOT");
  const auto mode = Environment(L"NR_NEXUS_FIXTURE_RECOVERY_MODE");
  if (id.size() != 32 || id.find_first_not_of(L"0123456789abcdef") != std::wstring::npos
      || !root.ends_with(L"\\tmp\\cross-api\\pipeline\\carrier-recovery-" + id)
      || (mode != L"Close" && mode != L"Abort") || Environment(L"NR_NEXUS_BRIDGE_STATS") != L"1") return {};
  Request request;
  request.source.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, frame.source_pid));
  if (!request.source) return {};
  const auto parent = Creation(request.source.get(), root + L"\\source_app.exe");
  const auto child = Creation(GetCurrentProcess(), root + L"\\NR-Nexus-Carrier\\nexus-carrier.exe");
  if (!parent || child <= parent) return {};
  request.key = std::format(L"Local\\NRNexusFixture.{}.{}.{}.{}.{}.{}.{}.{}", id, mode,
      frame.source_pid, parent, frame.source_window, GetCurrentProcessId(), child, frame.output_window);
  request.abrupt = mode == L"Abort";
  return request;
}

void Present(api::command_queue*, api::swapchain* chain, const api::rect*, const api::rect*, uint32_t,
             const api::rect*) noexcept {
  if (!chain || fired.test()) return;
  const auto frame = bridge::ReadSourceIdentity();
  if (!frame || frame->generation != 1 || frame->source_bits != 32 || !frame->sequence
      || !frame->visible || frame->editing || frame->redraw || frame->publisher_thread != GetCurrentThreadId()) return;
  const auto window = reinterpret_cast<HWND>(frame->output_window);
  if (chain->get_hwnd() != window || GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId()) return;
  try {
    static const Request request = Bind(*frame);
    if (!request.source || WaitForSingleObject(request.source.get(), 0) != WAIT_TIMEOUT) return;
    // Only the observer holding this exact pair of processes creates these
    // events, after verifying a run of completed, visible base frames.
    Handle arm(OpenEventW(SYNCHRONIZE, FALSE, (request.key + L".arm").c_str()), CloseHandle);
    if (!arm) return;
    Handle ack(OpenEventW(EVENT_MODIFY_STATE, FALSE, (request.key + L".ack").c_str()), CloseHandle);
    if (!ack || GetForegroundWindow() != GetAncestor(reinterpret_cast<HWND>(frame->source_window), GA_ROOT)
        || WaitForSingleObject(arm.get(), 0) != WAIT_OBJECT_0 || fired.test_and_set()) return;
    if (!request.abrupt && !PostMessageW(window, WM_CLOSE, 0, 0)) return;
    if (!SetEvent(ack.get())) return;
    // Same self-exit simulation as source_app --abrupt-at. No exceptions,
    // crash reporter, foreign process termination, or injected GPU faults.
    if (request.abrupt) TerminateProcess(GetCurrentProcess(), 91);
  } catch (...) {
    // No acknowledgement makes the test fail closed.
  }
}
}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "Nexus Carrier recovery fixture";

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    if (!bridge::IsCarrierProcess() || !reshade::register_addon(module)) return FALSE;
    reshade::register_event<reshade::addon_event::present>(Present);
  } else if (reason == DLL_PROCESS_DETACH) {
    reshade::unregister_event<reshade::addon_event::present>(Present);
    reshade::unregister_addon(module);
  }
  return TRUE;
}
