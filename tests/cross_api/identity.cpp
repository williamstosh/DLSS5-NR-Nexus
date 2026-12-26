/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <string>
#include <thread>

#include "../../ui/profile_hotkeys.hpp"

namespace {
// Exercise real message queues without activating a test window or moving
// the desktop focus. Only foreground and visibility are simulated.
HWND fixture_game = nullptr;
HWND Foreground() { return fixture_game; }
BOOL Visible(HWND window) { return window != nullptr; }
}  // namespace

#define GetForegroundWindow Foreground
#define IsWindowVisible Visible
#if defined(_WIN64)
#define NR_NEXUS_CARRIER_HOST 1
#endif
#include "../../bridge/identity.hpp"
#include "../../temporal/reflex_input.hpp"
#include "../../temporal/standalone_vfg_display_vrr.hpp"
#include "../../streamline_driver_takeover.hpp"
#undef IsWindowVisible
#undef GetForegroundWindow

namespace bridge = renodx::addons::dlss5::bridge;
namespace {
int64_t Now() {
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  return now.QuadPart;
}

HANDLE parked = nullptr, resume = nullptr;
LRESULT CALLBACK PauseNext(int code, WPARAM action, LPARAM data) {
  if (code == HC_ACTION && action == PM_REMOVE && reinterpret_cast<MSG*>(data)->message == WM_APP + 1) {
    SetEvent(parked);
    if (WaitForSingleObject(resume, 3000) != WAIT_OBJECT_0) ExitProcess(32);
  }
  return CallNextHookEx(nullptr, code, action, data);
}

void TestDetach(const wchar_t* executable, bool queue_only = false) {
  parked = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  const auto path = std::filesystem::path(executable).replace_extension(L".dll");
  const auto module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!module || !parked || !resume) ExitProcess(33);
  const auto observe = std::bit_cast<bool (*)(HWND, bool)>(GetProcAddress(module, "ObserveFixture"));
  std::thread owner([&] {
    MSG message{};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    const auto window = queue_only ? nullptr : CreateWindowExW(0, L"STATIC", nullptr, WS_POPUP,
                                                              0, 0, 8, 8, nullptr, nullptr, nullptr, nullptr);
    const auto next = SetWindowsHookExW(WH_GETMESSAGE, PauseNext, nullptr, GetCurrentThreadId());
    if (!next || !observe || (!queue_only && !window)) ExitProcess(34);
    for (int i = 0; i < 4; ++i) {
      if (!observe(window, queue_only) || (i != 3 && !observe(nullptr, false))) ExitProcess(34);
    }
    const bool posted = queue_only ? PostThreadMessageW(GetCurrentThreadId(), WM_APP + 1, 0, 0) != FALSE
                                   : PostMessageW(window, WM_APP + 1, 0, 0) != FALSE;
    if (!posted || !PeekMessageW(&message, window, WM_APP + 1, WM_APP + 1, PM_REMOVE)) ExitProcess(37);
    UnhookWindowsHookEx(next);
    if (window) DestroyWindow(window);
  });
  if (WaitForSingleObject(parked, 3000) != WAIT_OBJECT_0 || !observe(nullptr, false) || !FreeLibrary(module)) ExitProcess(35);
  // Do not resume a hook if its return address has already been unmapped.
  if (!GetModuleHandleW(path.c_str())) ExitProcess(36);
  SetEvent(resume);
  owner.join();
  const auto deadline = GetTickCount64() + 2000;
  while (GetModuleHandleW(path.c_str()) && GetTickCount64() < deadline) Sleep(1);
  if (GetModuleHandleW(path.c_str())) ExitProcess(38);
  CloseHandle(parked);
  CloseHandle(resume);
  std::printf("Win32 %zu-bit %s hook dispatch survived concurrent unload and retired the DLL\n",
              sizeof(void*) * 8, queue_only ? "thread-local" : "window");
}

bool QueueOnly(int argc, wchar_t** argv) {
  if (argc != 2 || std::wcscmp(argv[1], L"--queue-only")) return false;
  TestDetach(argv[0], true);
  return true;
}
}  // namespace

#if !defined(_WIN64)
namespace {
bridge::SourceInput input;
LRESULT CALLBACK SourceProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_APP) return static_cast<LRESULT>(input.Latest(Now()).input_ping);
  return DefWindowProcW(window, message, wparam, lparam);
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (QueueOnly(argc, argv)) return 0;
  if (argc != 2 || bridge::IsCarrierProcess()) return 1;
  const WNDCLASSW type{.lpfnWndProc = SourceProc, .hInstance = GetModuleHandleW(nullptr), .lpszClassName = L"NexusInputTest"};
  if (!RegisterClassW(&type)) return 2;
  fixture_game = CreateWindowExW(0, type.lpszClassName, nullptr, WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, type.hInstance, nullptr);
  if (!fixture_game) return 3;
  TestDetach(argv[0]);
  if (!input.Attach(fixture_game) || !input.Attach(fixture_game)) return 3;
  if (!bridge::OutputInForeground(fixture_game) || !bridge::HotkeyForeground()) return 4;
  const auto before = Now();
  MSG message{};
  if (!PostMessageW(fixture_game, WM_MOUSEMOVE, 0, 0) || !PeekMessageW(&message, fixture_game, WM_MOUSEMOVE, WM_MOUSEMOVE, PM_NOREMOVE)
      || input.Latest(Now()).input_qpc || !PeekMessageW(&message, fixture_game, WM_MOUSEMOVE, WM_MOUSEMOVE, PM_REMOVE)
      || !input.Latest(Now()).input_qpc || input.Latest(before).input_qpc || input.Latest(Now()).input_ping) return 5;
  if (!PostMessageW(fixture_game, WM_NULL, bridge::CARRIER_PING, 13) || !PeekMessageW(&message, fixture_game, 0, 0, PM_REMOVE)
      || input.Latest(before).input_ping || input.Latest(Now()).input_ping != 13) return 6;
  input.Detach();
  if (input.Latest(Now()).input_ping || !input.Attach(fixture_game) || input.Latest(Now()).input_qpc) return 7;
  std::wstring command = L"\"" + std::wstring(argv[1]) + L"\" " + std::to_wstring(GetCurrentProcessId())
      + L" " + std::to_wstring(reinterpret_cast<uintptr_t>(fixture_game));
  STARTUPINFOW startup{.cb = sizeof(startup)};
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(argv[1], command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) return 8;
  CloseHandle(process.hThread);
  const auto deadline = GetTickCount64() + 30000;
  while (GetTickCount64() < deadline) {
    const auto status = MsgWaitForMultipleObjectsEx(1, &process.hProcess, 200, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (status == WAIT_OBJECT_0 || status == WAIT_FAILED) break;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
  }
  DWORD result = 0;
  const bool complete = GetExitCodeProcess(process.hProcess, &result) && result != STILL_ACTIVE;
  CloseHandle(process.hProcess);
  input.Detach();
  DestroyWindow(fixture_game);
  return (complete ? static_cast<int>(result) : 9);
}
#else
int wmain(int argc, wchar_t** argv) {
  if (QueueOnly(argc, argv)) return 0;
  namespace nr = renodx::addons::dlss5;
  using nr::temporal_backend::WindowInput;
  using Stage = WindowInput::Stage;
  if (argc != 3 || !bridge::IsCarrierProcess() || bridge::ReadSourceIdentity() || bridge::HotkeyForeground()) return 10;
  fixture_game = reinterpret_cast<HWND>(std::wcstoull(argv[2], nullptr, 10));
  const auto output = CreateWindowExW(0, L"STATIC", nullptr, WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, nullptr, nullptr);
  if (!output || bridge::SourceInput{}.Attach(fixture_game)) return 11;
  TestDetach(argv[0]);
  bridge::SourceIdentity frame{
      .source_pid = std::wcstoul(argv[1], nullptr, 10), .source_bits = 32,
      .source_window = reinterpret_cast<uintptr_t>(fixture_game), .output_window = reinterpret_cast<uintptr_t>(output),
      .generation = 1, .sequence = 1, .source_qpc = Now(), .input_qpc = Now() + 1000, .visible = 1};
  bridge::PublishSourceIdentity(frame);
  const auto first = bridge::ReadSourceIdentity();
  if (!first || !first->display_epoch || first->input_qpc || !bridge::OutputInForeground(output)
      || bridge::OutputInForeground(fixture_game) || bridge::NexusReadSourceIdentityV1(1, &frame)) return 12;
  wchar_t game[2048]{}, carrier[2048]{};
  if (!bridge::DriverImagePath(frame.source_pid, game, 2048) || !bridge::DriverImagePath(GetCurrentProcessId(), carrier, 2048)
      || !_wcsicmp(game, carrier) || bridge::DriverImagePath(frame.source_pid, game, 1)) return 13;
  const auto settings = nr::driver_game_settings::Read();
  if (!settings.status && (settings.source_pid != frame.source_pid || settings.source_status != 0)) return 14;
  const auto cap = nr::temporal_backend::standalone_vfg::DisplayVrrProbe{}.ReadProcessFrameRateLimit();
  if (nr::driver_game_settings::HasFpsValue(settings) && cap != settings.fps.value) return 15;
  const auto management = nr::streamline_driver_takeover::Update({}, {.route_selected = true, .active = true});
  if (management.enabled || management.owned || management.manages_reflex) return 16;
  std::printf("DRS read-only source=%d/%d/%u output=%d/%d/%u\n", settings.source_status, settings.source_fps.status,
              settings.source_fps.value, settings.status, settings.fps.status, settings.fps.value);
  WindowInput input;
  const auto ping = RegisterWindowMessageW(L"NRNexusTest.Bridge.Identity.Ping");
  if (!input.StartReceiver(ping)) return 17;
  input.Attach(output, 0);
  const auto wait = [](auto condition) {
    const auto deadline = GetTickCount64() + 2000;
    do {
      if (condition()) return true;
      Sleep(1);
    } while (GetTickCount64() < deadline);
    return false;
  };
  if (!wait([&] { return input.AttachedReceiver() != 0; })) return 18;
  input.Advance(Stage::SLEEP, 1, 1, true);
  if (input.Advance(Stage::SUBMIT, 1, 1, true)) return 19;
  const auto probe = [&] {
    if (!PostThreadMessageW(input.AttachedReceiver(), ping, 0, 0)) return false;
    return wait([&] {
      DWORD_PTR result = 0;
      if (!SendMessageTimeoutW(fixture_game, WM_APP, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 100, &result)
          || !result || static_cast<uint32_t>(result) == frame.input_ping) return false;
      frame.input_ping = static_cast<uint32_t>(result);
      return true;
    });
  };
  if (!probe()) return 20;
  const auto publish = [&] {
    ++frame.sequence;
    frame.source_qpc = Now();
    frame.input_qpc = frame.source_qpc - 1;
    bridge::PublishSourceIdentity(frame);
  };
  ++frame.sequence;
  bridge::PublishSourceIdentity(frame);
  if (input.Advance(Stage::SUBMIT, 1, 2, true)) return 21;  // The source was captured before this probe.
  publish();
  if (!input.Advance(Stage::SUBMIT, 1, 3, true)) return 22;
  publish();
  if (input.Advance(Stage::SUBMIT, 1, 4, true)) return 23;
  if (!probe()) return 24;
  frame.redraw = 1;
  publish();
  if (bridge::OutputInForeground(output) || bridge::HotkeyForeground() || input.Advance(Stage::SUBMIT, 1, 5, true)) return 25;
  frame.redraw = 0;
  publish();
  if (input.Advance(Stage::SUBMIT, 1, 6, true)) return 26;
  if (!probe()) return 27;
  publish();
  bool late = false;
  std::thread([&] { late = input.Advance(Stage::SUBMIT, 1, 7, false); }).join();
  publish();
  if (late || input.Advance(Stage::SUBMIT, 1, 8, true)) return 28;
  if (!probe()) return 31;
  publish();
  input.Cancel();
  input.Advance(Stage::SLEEP, 2, 1, true);
  if (input.Advance(Stage::SUBMIT, 2, 1, true)) return 29;
  input.Detach();
  input.StopReceiver();

  // The foreground stub supplies real HWNDs from the two processes. Feed
  // synthetic key states to the same edge readers without injecting input.
  const auto source = fixture_game;
  nr::ui::hotkey::Edge toggle;
  nr::ui::ProfileKeyEdge monitor;
  const auto poll = [&](bool down, bool overlay) {
    const bool allowed = bridge::HotkeyForeground();
    return (toggle.Poll(VK_F6, down, 0, true, allowed, overlay) ? 1 : 0)
         | (monitor.Poll(VK_F11, true, down, allowed, overlay) ? 2 : 0);
  };
  if (!bridge::HotkeyForeground() || poll(false, false) || poll(true, false) != 3 || poll(true, false)) return 40;
  fixture_game = output;
  if (bridge::HotkeyForeground() || poll(true, false)) return 41;
  frame.editing = 1;
  frame.redraw = 1;
  publish();
  if (!bridge::HotkeyForeground() || bridge::OutputInForeground(output)
      || poll(true, true) || poll(false, true) || poll(true, true) != 3 || poll(true, true)) return 42;
  fixture_game = source;
  if (bridge::HotkeyForeground() || poll(true, true)) return 43;
  frame.editing = frame.redraw = 0;
  publish();
  if (poll(true, false) || poll(false, false) || poll(true, false) != 3) return 44;
  frame.visible = 0;
  publish();
  if (bridge::HotkeyForeground()) return 45;
  frame.visible = 1;
  frame.sequence = 0;
  bridge::PublishSourceIdentity(frame);
  if (bridge::HotkeyForeground()) return 46;
  ++frame.sequence;
  frame.source_pid = GetCurrentProcessId();
  bridge::PublishSourceIdentity(frame);
  if (bridge::ReadSourceIdentity() || bridge::OutputInForeground(output) || bridge::HotkeyForeground()) return 30;
  bridge::PublishSourceIdentity({});
  DestroyWindow(output);
  std::puts("MOCK x86 to x64: F6/F11 foreground, editor redraw, focus transfer and held-key suppression passed");
  std::puts("MOCK x86 to x64: private pump ping, scope, stale capture, duplicate, redraw, late worker, cancel passed");
  return 0;
}
#endif
