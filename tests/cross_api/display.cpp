/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <thread>

#include "../../bridge/protocol.hpp"
#include "../../hdr/display.hpp"

namespace {
using Microsoft::WRL::ComPtr;

void Check(bool ok, const char* label) {
  if (!ok) {
    std::fprintf(stderr, "Display fixture failed: %s (Win32 %lu)\n", label, GetLastError());
    std::exit(1);
  }
}

void CheckHr(HRESULT hr, const char* label) {
  if (hr != S_OK) {
    std::fprintf(stderr, "Display fixture failed: %s (0x%08lx)\n", label, hr);
    std::exit(1);
  }
}

// The test never reads a player's keyboard, changes foreground focus or
// activates a desktop. The synthetic input feeds real Win32 window styles.
HWND fixture_focus = nullptr;
bool deny_activation = false, chord_down = false;
bool allow_hotkey = false;
HWND hotkey_window = nullptr;
int hotkey_id = 0;
unsigned key_polls = 0, activation_attempts = 0;
ULONGLONG clock_ms = 1000;
}  // namespace

#define GetForegroundWindow() ForegroundForTest()
#define SetForegroundWindow(window) ActivateForTest(window)
#define GetAsyncKeyState(key) KeyForTest(key)
#define RegisterHotKey(window, id, mods, key) RegisterForTest(window, id, mods, key)
#define UnregisterHotKey(window, id) UnregisterForTest(window, id)
#define GetTickCount64() clock_ms
namespace {
HWND ForegroundForTest() { return fixture_focus; }
BOOL ActivateForTest(HWND window) {
  ++activation_attempts;
  if (deny_activation) return FALSE;
  fixture_focus = window;
  return TRUE;
}
SHORT KeyForTest(int key) {
  ++key_polls;
  Check(key == VK_HOME || key == VK_SHIFT || key == VK_CONTROL, "unexpected input query");
  return (chord_down ? -32768 : 0);
}
BOOL RegisterForTest(HWND window, int id, UINT modifiers, UINT key) {
  Check(!hotkey_window && IsWindowVisible(window) && fixture_focus
            && modifiers == (MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT) && key == VK_HOME, "scoped shortcut binding");
  if (!allow_hotkey) return FALSE;
  hotkey_window = window;
  hotkey_id = id;
  return TRUE;
}
BOOL UnregisterForTest(HWND window, int id) {
  Check(window == hotkey_window && hotkey_id == id, "balanced shortcut release");
  hotkey_window = nullptr;
  hotkey_id = 0;
  return TRUE;
}
}  // namespace
#include "../../bridge/display.hpp"
#undef GetForegroundWindow
#undef SetForegroundWindow
#undef GetAsyncKeyState
#undef RegisterHotKey
#undef UnregisterHotKey
#undef GetTickCount64

namespace {
namespace bridge = renodx::addons::dlss5::bridge;
constexpr auto SDR = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
constexpr auto PQ = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
constexpr auto SCRGB = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
constexpr wchar_t REMOTE_CLASS[] = L"NexusDisplayRemoteFixture";

HWND SourceWindow() {
  return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"Source fixture", WS_POPUP,
                         40, 50, 64, 48, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc == 2 && std::wcscmp(argv[1], L"--remote-source") == 0) {
    const auto instance = GetModuleHandleW(nullptr);
    const WNDCLASSW description{.lpfnWndProc = DefWindowProcW, .hInstance = instance, .lpszClassName = REMOTE_CLASS};
    Check(RegisterClassW(&description) != 0, "remote fixture class");
    const auto remote = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, REMOTE_CLASS, L"", WS_POPUP | WS_VISIBLE,
                                        50, 60, 80, 60, nullptr, nullptr, instance, nullptr);
    Check(remote != nullptr, "remote fixture source");
    const auto start = GetTickCount64();
    while (IsWindow(remote) && GetTickCount64() - start < 5000) {
      MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
      MSG message{};
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        DispatchMessageW(&message);
      }
    }
    return (IsWindow(remote) ? 1 : 0);
  }
  auto desktop_name = L"NexusDisplayTest-" + std::to_wstring(GetCurrentProcessId());
  const auto private_desktop = CreateDesktopW(desktop_name.c_str(), nullptr, nullptr, 0,
      DESKTOP_CREATEWINDOW | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_ENUMERATE, nullptr);
  Check(private_desktop != nullptr, "create isolated fixture desktop");
  std::thread([&] {
    Check(SetThreadDesktop(private_desktop) != FALSE, "bind fixture thread without switching desktops");
    const auto dpi = GetThreadDpiAwarenessContext();
    const HWND source = SourceWindow();
    Check(source != nullptr, "create source");
    const auto pid = GetCurrentProcessId();
    bridge::CarrierDisplay display;
    Check(!display.Open(nullptr, pid) && !display.Open(source, pid + 1), "missing or foreign source");
    Check(display.Open(source, pid) && !display.Open(source, pid), "single display ownership");
    Check(!display.Visible() && !display.Editing() && display.Update(true) && !display.Visible(), "hidden source");
    const auto output = display.Window();
    Check(GetWindow(output, GW_OWNER) == nullptr, "no cross-process ownership");
    Check(SendMessageW(output, WM_NCHITTEST, 0, 0) == HTTRANSPARENT, "passive hit testing");
    Check(SendMessageW(output, WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE, "passive mouse activation");
    const auto passive = [&] {
      constexpr LONG_PTR REQUIRED = WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW;
      return (GetWindowLongPtrW(output, GWL_EXSTYLE) & REQUIRED) == REQUIRED;
    };
    Check(passive(), "cross-process click-through styles");
    ShowWindow(source, SW_SHOWNOACTIVATE);
    Check(display.Update(true) && !display.Visible() && !key_polls, "background never reads keys");
    fixture_focus = source;
    Check(display.Update(false) && !display.Visible() && !key_polls, "no image before first Present");
    Check(display.Update(false, true) && !display.Visible(), "idle never reveals a hidden chain");
    Check(display.Update(true) && display.Visible() && !activation_attempts, "no automatic focus");
    Check(display.Update(false, true) && display.Visible() && !activation_attempts, "idle source, unchanged client");
    Check(GetWindow(source, GW_HWNDPREV) == output, "output above source");
    Check(SetWindowPos(source, HWND_TOPMOST, 70, 80, 75, 55, SWP_NOACTIVATE) != FALSE, "move source");
    Check(display.Update(false, true) && !display.Visible(), "a held image cannot follow a moved client");
    RECT game{}, carrier{};
    Check(display.Update(true) && GetWindowRect(source, &game) && GetWindowRect(output, &carrier)
              && EqualRect(&game, &carrier) && (GetWindowLongPtrW(output, GWL_EXSTYLE) & WS_EX_TOPMOST),
          "client pixel alignment and foreground topmost band");
    const auto polls_before_hide = key_polls;
    fixture_focus = nullptr;
    Check(display.Update(false, true) && !display.Visible(), "do not hold an unfocused source");
    Check(display.Update(true) && !display.Visible() && !(GetWindowLongPtrW(output, GWL_EXSTYLE) & WS_EX_TOPMOST)
              && key_polls == polls_before_hide, "Alt+Tab hides and demotes without polling");
    Check(SetWindowPos(source, HWND_NOTOPMOST, 70, 80, 75, 55, SWP_NOACTIVATE) != FALSE, "demote source");
    fixture_focus = source;
    const auto toggle = [&] {
      chord_down = false;
      Check(display.Update(true), "arm chord");
      chord_down = true;
      Check(display.Update(true) && display.Update(true), "trigger chord once");
    };
    toggle();
    Check(display.Editing() && !passive() && fixture_focus == output && activation_attempts == 1
              && SendMessageW(output, WM_NCHITTEST, 0, 0) == HTCLIENT, "explicit interactive activation");
    Check(display.TakeLegacyToggle() && !display.TakeLegacyToggle(), "old edit chord emits one compatibility event");
    toggle();
    Check(!display.Editing() && passive() && fixture_focus == source && activation_attempts == 2, "return focus");
    Check(display.TakeLegacyToggle() && !display.TakeLegacyToggle(), "old close chord emits one compatibility event");
    deny_activation = true;
    toggle();
    Check(display.Editing() && fixture_focus == source, "brief manual activation opportunity");
    clock_ms += 2001;
    Check(display.Update(true) && !display.Editing() && passive(), "restore click-through after activation denial");
    deny_activation = false;
    toggle();
    fixture_focus = nullptr;
    const auto attempts = activation_attempts;
    Check(display.Update(true) && !display.Visible() && !display.Editing() && activation_attempts == attempts,
          "Alt+Tab during editing does not reclaim foreground");
    Check(!display.RequestEditing(true) && activation_attempts == attempts,
          "menu request cannot activate a hidden or unrelated foreground");
    fixture_focus = source;
    Check(display.Update(true) && display.Visible(), "source focus recovers passive display");
    deny_activation = true;
    Check(display.RequestEditing(true) && display.Editing() && fixture_focus == source && !display.TakeLegacyToggle(),
          "the add-on menu request enters the existing editing path without another hotkey");
    const auto first_attempt = activation_attempts;
    clock_ms += 199;
    Check(display.Update(true) && activation_attempts == first_attempt, "pending activation waits for the existing edit interval");
    deny_activation = false;
    ++clock_ms;
    Check(display.Update(true) && display.Editing() && fixture_focus == output && activation_attempts == first_attempt + 1,
          "a normal source foreground grant completes the same explicit menu request");
    Check(display.Update(true) && activation_attempts == first_attempt + 1, "actual editor ownership needs no further activation");
    Check(display.RequestEditing(false) && !display.Editing() && passive() && fixture_focus == source && !display.TakeLegacyToggle(),
          "closing the add-on menu returns focus in the same ownership transaction");
    Check(display.Update(false) && !display.Visible(), "stale image hidden");
    Check(SetWindowPos(source, nullptr, 85, 110, 68, 52, SWP_NOACTIVATE | SWP_NOZORDER)
              && display.Update(false) && !display.Visible() && GetWindowRect(source, &game)
              && GetWindowRect(output, &carrier) && EqualRect(&game, &carrier), "hidden move before first new frame");
    allow_hotkey = true;
    const auto polls = key_polls;
    Check(display.Update(true) && hotkey_window == output, "bind active shortcut");
    SendMessageW(output, WM_HOTKEY, hotkey_id, MAKELPARAM(MOD_CONTROL | MOD_SHIFT, VK_HOME));
    Check(display.Update(true) && display.Editing() && fixture_focus == output, "enter while input polling blocked");
    SendMessageW(output, WM_HOTKEY, hotkey_id, MAKELPARAM(MOD_CONTROL | MOD_SHIFT, VK_HOME));
    Check(display.Update(true) && !display.Editing() && fixture_focus == source && key_polls == polls,
          "leave while input polling blocked");
    SendMessageW(output, WM_ACTIVATE, WA_INACTIVE, 0);
    Check(hotkey_window == nullptr && display.Update(true) && hotkey_window == output, "unbind on focus loss");
    ShowWindow(source, SW_SHOWMINNOACTIVE);
    Check(display.Update(true) && !display.Visible() && !hotkey_window, "minimized source");
    ShowWindow(source, SW_SHOWNOACTIVATE);
    SendMessageW(output, WM_CLOSE, 0, 0);
    Check(!display.Update(true) && IsWindow(output), "close request defers destruction until swapchain retirement");
    display.Close();
    Check(!IsWindow(output) && AreDpiAwarenessContextsEqual(dpi, GetThreadDpiAwarenessContext()), "release HWND and DPI");
    Check(display.Open(source, pid), "reopen");
    DestroyWindow(source);
    Check(!display.Update(true) && !display.Visible(), "source lost");
    display.Close();

    // WindowFromPoint from an independent thread cannot rely on same-thread
    // HTTRANSPARENT. Check actual system hit testing against a different PID.
    wchar_t path[32768]{};
    const auto length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    Check(length && length < ARRAYSIZE(path), "fixture path");
    auto command = L"\"" + std::wstring(path) + L"\" --remote-source";
    STARTUPINFOW startup{.cb = sizeof(STARTUPINFOW), .lpDesktop = desktop_name.data()};
    PROCESS_INFORMATION child{};
    Check(CreateProcessW(path, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                         &startup, &child) != FALSE, "start isolated source process");
    CloseHandle(child.hThread);
    const bridge::OwnedHandle process(child.hProcess);
    HWND remote = nullptr;
    for (unsigned n = 0; n < 200; ++n) {
      remote = FindWindowW(REMOTE_CLASS, nullptr);
      if (remote && IsWindowVisible(remote)) break;
      if (WaitForSingleObject(process.get(), 10) != WAIT_TIMEOUT) break;
    }
    Check(remote && IsWindowVisible(remote) && display.Open(remote, child.dwProcessId), "cross-process association");
    fixture_focus = remote;
    RECT area{}, expected{};
    Check(GetWindowRect(display.Window(), &area) && GetWindowRect(remote, &expected) && EqualRect(&area, &expected),
          "mixed DPI physical alignment with remote client");
    const auto hit = [&] {
      HWND result = nullptr;
      std::thread([&] {
        Check(SetThreadDesktop(private_desktop) != FALSE, "bind independent hit-test thread");
        Check(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != nullptr, "hit-test DPI");
        result = WindowFromPoint({(area.left + area.right) / 2, (area.top + area.bottom) / 2});
      }).join();
      return result;
    };
    Check(hit() == remote, "baseline input on remote source");
    Check(display.Update(true) && display.Visible(), "show against remote source");
    Check(hit() == remote, "cross-process click-through");
    SendMessageW(display.Window(), WM_HOTKEY, hotkey_id, MAKELPARAM(MOD_CONTROL | MOD_SHIFT, VK_HOME));
    Check(display.Update(true) && display.Editing() && hit() == display.Window(), "interactive hit-test ownership");
    std::printf("Remote HWND: source DPI=%u carrier DPI=%u extent=%ldx%ld; hit=source -> source -> editor\n",
                GetDpiForWindow(remote), GetDpiForWindow(display.Window()), area.right - area.left, area.bottom - area.top);
    Check(PostMessageW(remote, WM_CLOSE, 0, 0) != FALSE, "close remote source");
    DWORD result = 1;
    Check(WaitForSingleObject(process.get(), 5000) == WAIT_OBJECT_0 && GetExitCodeProcess(process.get(), &result)
              && result == 0, "remote source exit");
    Check(!display.Update(true) && !display.Visible() && !hotkey_window, "remote exit retires active editor");
    display.Close();
    fixture_focus = nullptr;
  }).join();
  Check(CloseDesktop(private_desktop) != FALSE, "retire fixture desktop");
  std::puts("MOCK input, real cross-process HWND: geometry, hit testing, focus, timeout, loss and retirement passed");
  if (argc == 2 && std::wcscmp(argv[1], L"--window-only") == 0) return 0;

  // Only hidden windows on the active desktop. A completed flip and queue
  // signal are not evidence of a visible frame, display HDR mode or latency.
  const auto source = SourceWindow();
  bridge::CarrierDisplay display;
  Check(source && display.Open(source, GetCurrentProcessId()), "open hidden native output");
  Check(bridge::SetCarrierColor(nullptr, SDR) == E_INVALIDARG, "null swapchain");
  {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<ID3D12Device> device;
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 gpu{};
    CheckHr(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "factory");
    CheckHr(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "native device");
    CheckHr(factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)), "same adapter");
    CheckHr(adapter->GetDesc1(&gpu), "GPU identity");
    Check(!(gpu.Flags & DXGI_ADAPTER_FLAG_SOFTWARE), "hardware device");
    std::printf("NATIVE_GPU: vendor=%04x device=%04x LUID=%08lx:%08lx\n",
                gpu.VendorId, gpu.DeviceId, gpu.AdapterLuid.HighPart, gpu.AdapterLuid.LowPart);
    const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    ComPtr<ID3D12CommandQueue> queue;
    CheckHr(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "queue");
    const DXGI_SWAP_CHAIN_DESC1 desc{.Width = 64, .Height = 48, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
    ComPtr<IDXGISwapChain1> initial;
    ComPtr<IDXGISwapChain3> chain;
    CheckHr(factory->CreateSwapChainForHwnd(queue.Get(), display.Window(), &desc, nullptr, nullptr, &initial),
            "create flip swapchain on hidden layered HWND");
    CheckHr(initial.As(&chain), "swapchain3");
    namespace hdr = renodx::addons::dlss5::hdr;
    const auto target = hdr::SwapchainDisplayOutput(chain.Get());
    const auto physical = hdr::DescribeDisplayOutput(target.Get());
    Check(physical && physical->Monitor == MonitorFromWindow(source, MONITOR_DEFAULTTONULL),
          "source and actual swapchain display agree");
    const auto brightness = hdr::QueryDisplayBrightness(*physical);
    Check(brightness == hdr::QueryDisplayBrightness(source, factory.Get()), "source and physical brightness agree");
    std::printf("Physical DXGI output: OS HDR active=%u peak=%u nits SDR white=%.1f nits monitors=%d\n",
                brightness.hdr_active, brightness.peak_nits, brightness.sdr_white_nits, GetSystemMetrics(SM_CMONITORS));
    const DXGI_HDR_METADATA_HDR10 metadata{
        .RedPrimary = {35400, 14600}, .GreenPrimary = {8500, 39850}, .BluePrimary = {6550, 2300},
        .WhitePoint = {15635, 16450}, .MaxMasteringLuminance = 1000, .MinMasteringLuminance = 1,
        .MaxContentLightLevel = 1000, .MaxFrameAverageLightLevel = 400};
    Check(bridge::SetCarrierColor(chain.Get(), SDR, &metadata) == E_INVALIDARG, "metadata on SDR rejected");
    Check(bridge::SetCarrierColor(chain.Get(), PQ) == DXGI_ERROR_UNSUPPORTED
              && bridge::SetCarrierColor(chain.Get(), SCRGB) == DXGI_ERROR_UNSUPPORTED, "mismatched signal rejected");

    const auto render = [&](DXGI_COLOR_SPACE_TYPE color) {
      CheckHr(bridge::SetCarrierColor(chain.Get(), color, (color == PQ ? &metadata : nullptr)), "source signaling");
      ComPtr<ID3D12Resource> buffer;
      CheckHr(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&buffer)), "obtain buffer");
      ComPtr<ID3D12DescriptorHeap> heap;
      const D3D12_DESCRIPTOR_HEAP_DESC layout{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
      CheckHr(device->CreateDescriptorHeap(&layout, IID_PPV_ARGS(&heap)), "RTV heap");
      const auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
      device->CreateRenderTargetView(buffer.Get(), nullptr, rtv);
      ComPtr<ID3D12CommandAllocator> allocator;
      ComPtr<ID3D12GraphicsCommandList> list;
      CheckHr(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "allocator");
      CheckHr(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                        IID_PPV_ARGS(&list)), "command list");
      D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {buffer.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET}};
      list->ResourceBarrier(1, &barrier);
      constexpr float PIXEL[4]{.125f, .25f, .5f, 1.f};
      list->ClearRenderTargetView(rtv, PIXEL, 0, nullptr);
      barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
      barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
      list->ResourceBarrier(1, &barrier);
      CheckHr(list->Close(), "close commands");
      ID3D12CommandList* commands[]{list.Get()};
      queue->ExecuteCommandLists(1, commands);
      CheckHr(chain->Present(0, 0), "hidden flip Present");
      ComPtr<ID3D12Fence> fence;
      CheckHr(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "create fence");
      CheckHr(queue->Signal(fence.Get(), 1), "signal");
      const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      Check(event != nullptr, "completion event");
      CheckHr(fence->SetEventOnCompletion(1, event), "bind event");
      Check(WaitForSingleObject(event, 5000) == WAIT_OBJECT_0 && fence->GetCompletedValue() == 1, "finite GPU completion");
      CloseHandle(event);
      Check(!display.Visible(), "hidden probe");
      std::printf("NATIVE_GPU: format=%u source_space=%u hidden flip Present=S_OK fence=1\n",
                  buffer->GetDesc().Format, color);
    };
    render(SDR);
    CheckHr(chain->ResizeBuffers(2, 64, 48, DXGI_FORMAT_R10G10B10A2_UNORM, 0), "ten-bit resize");
    UINT supported = 0;
    CheckHr(chain->CheckColorSpaceSupport(PQ, &supported), "PQ check");
    if (supported & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) {
      render(PQ);
    } else {
      Check(bridge::SetCarrierColor(chain.Get(), PQ, &metadata) == DXGI_ERROR_UNSUPPORTED, "PQ unavailable");
      std::puts("NATIVE_GPU: PQ unsupported on this output");
    }
    render(SDR);
    CheckHr(chain->ResizeBuffers(2, 64, 48, DXGI_FORMAT_R16G16B16A16_FLOAT, 0), "FP16 resize");
    render(SCRGB);
  }
  display.Close();
  DestroyWindow(source);
  return 0;
}
