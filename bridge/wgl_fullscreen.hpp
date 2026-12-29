/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace renodx::addons::dlss5::bridge {

// The OpenGL proxy or Vulkan layer owns the policy. Temporary WGL contexts
// may unload every add-on, and DXVK switches modes before vkCreateSwapchainKHR.
class WglFullscreen {
 public:
  static constexpr char SECTION[] = "RenoDX.DLSS5";
  static constexpr char KEY[] = "NRFullscreenMode";

  static bool Enabled(const std::vector<std::string>& elements) noexcept {
    return elements.size() == 1 && elements.front() == "1";
  }

  struct Display {
    WCHAR name[CCHDEVICENAME]{};
    DEVMODEW current{};
    bool primary = false;
  };

  struct Caller {
    HMODULE module = nullptr;
    bool extended = false;
    bool wide = false;
    bool dxvk = false;
  };

  enum class Action { ENTER, LEAVE, DECLINED, CHANGED, HOT_ENTER };
  enum class Native { ORIGIN, STATE, DISPLAY, MODE, OWNERSHIP };

  void Configure(bool force, bool native_handoff = false) noexcept {
    std::lock_guard lock(mutex_);
    if (force_ != force || native_handoff_ != native_handoff) ++generation_;
    force_ = force;
    native_handoff_ = native_handoff;
  }

  bool HasNativeHandoff() noexcept {
    std::lock_guard lock(mutex_);
    return force_ && native_handoff_ && !pending_ && !owner_.module
        && std::any_of(native_.begin(), native_.end(), [&](const auto& entry) {
             return entry.receipt && entry.attempted != generation_;
           });
  }

  bool Forced() noexcept {
    std::lock_guard lock(mutex_);
    return force_;
  }

  bool Owned(const wchar_t* display = nullptr) noexcept {
    std::lock_guard lock(mutex_);
    return owner_.module && (!display || !_wcsicmp(display, desktop_.name));
  }

  bool OwnsWindow(HWND window) noexcept {
    if (!window || !Owned()) return false;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    return monitor && GetMonitorInfoW(monitor, &info) && Owned(info.szDevice);
  }

  static bool SameMode(const DEVMODEW& left, const DEVMODEW& right) noexcept {
    return left.dmPelsWidth == right.dmPelsWidth && left.dmPelsHeight == right.dmPelsHeight
        && left.dmBitsPerPel == right.dmBitsPerPel && left.dmDisplayFrequency == right.dmDisplayFrequency
        && left.dmPosition.x == right.dmPosition.x && left.dmPosition.y == right.dmPosition.y
        && left.dmDisplayOrientation == right.dmDisplayOrientation && left.dmDisplayFlags == right.dmDisplayFlags
        && left.dmDisplayFixedOutput == right.dmDisplayFixedOutput;
  }

  static bool ReadModes(const WCHAR* name, Display& display, DEVMODEW& normal) noexcept {
    DISPLAY_DEVICEW device{};
    device.cb = sizeof(device);
    for (DWORD index = 0; EnumDisplayDevicesW(nullptr, index, &device, 0); ++index) {
      const bool primary = (device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
      if (!(device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) || (device.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER)
          || (name ? _wcsicmp(name, device.DeviceName) != 0 : !primary)) continue;
      std::memcpy(display.name, device.DeviceName, sizeof(display.name));
      display.primary = primary;
      display.current.dmSize = sizeof(DEVMODEW);
      normal.dmSize = sizeof(normal);
      return EnumDisplaySettingsW(display.name, ENUM_CURRENT_SETTINGS, &display.current)
          && EnumDisplaySettingsW(display.name, ENUM_REGISTRY_SETTINGS, &normal);
    }
    return false;
  }

  static bool ReadDesktop(const WCHAR* name, Display& display, DEVMODEW& normal) noexcept {
    // An earlier native request needs a real restore before claiming that display.
    return ReadModes(name, display, normal) && SameMode(display.current, normal);
  }

  // A driver-enumerated mode may include layout fields. Never virtualize
  // a layout change, including moving a secondary display to the origin.
  template <typename Mode>
  static bool Supported(const Mode& mode, const DEVMODEW& current) noexcept {
    constexpr DWORD SIZE = DM_PELSWIDTH | DM_PELSHEIGHT;
    constexpr DWORD ALLOWED = SIZE | DM_BITSPERPEL | DM_DISPLAYFLAGS | DM_DISPLAYFREQUENCY
        | DM_POSITION | DM_DISPLAYORIENTATION | DM_DISPLAYFIXEDOUTPUT;
    // EnumDisplaySettings can report only the public prefix ending at
    // dmDisplayFrequency (124 bytes ANSI or 188 UTF-16), even on current
    // Windows. No later fields or driver-private bytes are needed here.
    constexpr auto PREFIX = offsetof(Mode, dmDisplayFrequency) + sizeof(DWORD);
    return (mode.dmSize == PREFIX || mode.dmSize == sizeof(Mode)) && !mode.dmDriverExtra
        && mode.dmPelsWidth && mode.dmPelsHeight
        && (mode.dmFields & SIZE) == SIZE && !(mode.dmFields & ~ALLOWED)
        && (!(mode.dmFields & DM_POSITION) || (mode.dmPosition.x == current.dmPosition.x
                                             && mode.dmPosition.y == current.dmPosition.y))
        && (!(mode.dmFields & DM_DISPLAYORIENTATION) || mode.dmDisplayOrientation == current.dmDisplayOrientation)
        && (!(mode.dmFields & DM_DISPLAYFIXEDOUTPUT) || mode.dmDisplayFixedOutput == current.dmDisplayFixedOutput);
  }

  // No Win32, driver, log or add-on calls under the ledger lock. Recheck the
  // generation after CDS_TEST so a concurrent real transition always wins.
  template <typename Mode, typename Io, typename Call>
  LONG Change(Caller caller, const WCHAR* target, Mode* mode, DWORD flags, HWND window, void* parameter,
              Io& io, Call call) {
    if (flags & CDS_TEST) return call(mode, flags);
    const bool enter = flags == CDS_FULLSCREEN && mode;
    const bool leave = (!mode && flags == CDS_FULLSCREEN) || (!caller.extended && !flags);
    bool candidate = caller.module && !window && !parameter && (enter || leave);
    bool report;
    uint64_t generation;
    {
      std::lock_guard lock(mutex_);
      generation = generation_;
      report = force_ && enter;
      candidate = candidate && !pending_ && (enter ? force_ : owner_.module != nullptr)
          && (!owner_.module || (owner_.module == caller.module && owner_.wide == caller.wide
                                && owner_.extended == caller.extended && named_ == (target != nullptr)));
    }
    Display before{};
    if (!candidate) {
      if (report) io.Pass(caller.module ? Native::STATE : Native::ORIGIN, mode);
      return Forward(caller, target, mode, flags, !window && !parameter, io, call);
    }
    if (!io.Read(target, before)) {
      if (report) io.Pass(Native::DISPLAY, mode);
      return Forward(caller, target, mode, flags, !window && !parameter, io, call);
    }
    if (mode && !Supported(*mode, before.current)) {
      if (report) io.Pass(Native::MODE, mode);
      return Forward(caller, target, mode, flags, !window && !parameter, io, call);
    }
    if (leave) {
      const auto& original = before.current;
      bool paired = !mode || (mode->dmPelsWidth == original.dmPelsWidth && mode->dmPelsHeight == original.dmPelsHeight
          && (!(mode->dmFields & DM_BITSPERPEL) || mode->dmBitsPerPel == original.dmBitsPerPel)
          && (!(mode->dmFields & DM_DISPLAYFREQUENCY) || mode->dmDisplayFrequency == original.dmDisplayFrequency)
          && (!(mode->dmFields & DM_DISPLAYFLAGS) || mode->dmDisplayFlags == original.dmDisplayFlags));
      {
        std::lock_guard lock(mutex_);
        paired = paired && generation == generation_ && SameDisplay(before, desktop_);
        if (paired) {
          owner_ = {};
          ++generation_;
        }
      }
      if (!paired) return Forward(caller, target, mode, flags, !window && !parameter, io, call);
      io.Trace(Action::LEAVE, before, mode, DISP_CHANGE_SUCCESSFUL);
      return DISP_CHANGE_SUCCESSFUL;
    }
    {
      std::lock_guard lock(mutex_);
      candidate = generation == generation_ && (!owner_.module || SameDisplay(before, desktop_))
          && std::none_of(native_.begin(), native_.end(), [&](const NativeDisplay& entry) {
               return entry.device.empty() ? before.primary : !_wcsicmp(entry.device.c_str(), before.name);
             });
    }
    if (!candidate) {
      if (report) io.Pass(Native::OWNERSHIP, mode);
      return Forward(caller, target, mode, flags, !window && !parameter, io, call);
    }
    Mode copy{};
    const auto bytes = mode->dmSize == sizeof(Mode) ? sizeof(Mode) : offsetof(Mode, dmDisplayFrequency) + sizeof(DWORD);
    std::memcpy(&copy, mode, bytes);
    const LONG result = call(&copy, CDS_TEST);
    if (result != DISP_CHANGE_SUCCESSFUL) {
      io.Trace(Action::DECLINED, before, mode, result);
      return result;
    }
    Display after{};
    bool confirmed = io.Read(target, after) && SameDisplay(before, after);
    {
      std::lock_guard lock(mutex_);
      confirmed = confirmed && generation == generation_;
      // DXVK's WSI skips its restore call when the desktop is unchanged.
      // Retaining a WGL receipt here would strand the first monitor.
      if (confirmed && !caller.dxvk) {
        owner_ = caller;
        named_ = target != nullptr;
        desktop_ = after;
        ++generation_;
      }
    }
    const LONG status = confirmed ? DISP_CHANGE_SUCCESSFUL : DISP_CHANGE_FAILED;
    io.Trace(confirmed ? Action::ENTER : Action::CHANGED, before, mode, status);
    return status;
  }

  // Called by the actual source's outer WGL Swap after ReShade returns, not
  // while recording its callbacks or during initial configuration. The
  // native receipt and current/registered desktop are verified independently.
  template <typename Io, typename Restore>
  bool AdoptNative(HWND window, Io& io, Restore restore) {
    if (!window || !HasNativeHandoff()) return false;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return false;
    NativeReceipt receipt;
    uint64_t generation;
    {
      std::lock_guard lock(mutex_);
      if (!force_ || !native_handoff_ || pending_ || owner_.module) return false;
      const auto found = std::find_if(native_.begin(), native_.end(), [&](const NativeDisplay& entry) {
        return entry.receipt && entry.attempted != generation_
               && !_wcsicmp(entry.receipt->entered.name, info.szDevice);
      });
      if (found == native_.end()) return false;
      receipt = *found->receipt;
      generation = generation_;
      found->attempted = generation;
      ++pending_;
    }
    Display observed{}, after{};
    DEVMODEW normal{};
    bool restored = false;
    if (ReadModes(receipt.entered.name, observed, normal)
        && SameDisplay(observed, receipt.entered) && SameMode(normal, receipt.desktop.current)) {
      auto mode = receipt.desktop.current;
      const LONG status = SameDisplay(observed, receipt.desktop)
          ? DISP_CHANGE_SUCCESSFUL : restore(receipt.desktop.name, &mode);
      restored = status == DISP_CHANGE_SUCCESSFUL && ReadModes(receipt.desktop.name, after, normal)
          && SameDisplay(after, receipt.desktop) && SameMode(normal, receipt.desktop.current);
    }
    {
      std::lock_guard lock(mutex_);
      --pending_;
      restored = restored && force_ && native_handoff_ && generation == generation_;
      if (restored) {
        owner_ = receipt.caller;
        named_ = receipt.named;
        desktop_ = after;
        native_.erase(std::remove_if(native_.begin(), native_.end(), [&](const NativeDisplay& entry) {
          return entry.receipt && !_wcsicmp(entry.receipt->entered.name, after.name);
        }), native_.end());
        ++generation_;
      }
    }
    if (restored) io.Trace(Action::HOT_ENTER, after, &receipt.entered.current, DISP_CHANGE_SUCCESSFUL);
#if defined(NR_NEXUS_DEV_CONTROL)
    else io.TraceAdoption(receipt.desktop, receipt.entered, observed, after, normal);
#endif
    return restored;
  }

 private:
  struct NativeReceipt {
    Caller caller;
    bool named = false;
    Display desktop, entered;
  };

  struct NativeDisplay {
    std::wstring device;
    std::optional<NativeReceipt> receipt;
    uint64_t attempted = 0;
  };

  static bool SameCaller(const Caller& left, const Caller& right) noexcept {
    return left.module == right.module && left.wide == right.wide && left.extended == right.extended;
  }

  static bool SameDisplay(const Display& left, const Display& right) noexcept {
    return left.primary == right.primary && !_wcsicmp(left.name, right.name) && SameMode(left.current, right.current);
  }

  template <typename Mode, typename Io, typename Call>
  LONG Forward(Caller caller, const WCHAR* target, Mode* mode, DWORD flags, bool source_request, [[maybe_unused]] Io& io, Call call) {
    const bool enter = source_request && caller.module && !caller.dxvk && mode && flags == CDS_FULLSCREEN;
    const std::wstring device = target ? target : L"";
    const auto matches = [&](const NativeDisplay& entry) {
      return !_wcsicmp(entry.device.c_str(), device.c_str());
    };
    std::optional<NativeReceipt> prior;
    bool observe = false;
    [[maybe_unused]] bool watched = false;
    uint64_t generation;
    {
      std::lock_guard lock(mutex_);
      generation = ++generation_;
      ++pending_;
      watched = native_handoff_;
      observe = watched && enter;
      if (observe) {
        if (const auto found = std::find_if(native_.begin(), native_.end(), matches);
            found != native_.end() && found->receipt
            && SameCaller(found->receipt->caller, caller) && found->receipt->named == (target != nullptr)) {
          prior = found->receipt;
        }
      }
    }
    Display before{}, desktop{}, entered{};
    DEVMODEW normal{};
    bool owned = observe && ReadModes(target, before, normal) && Supported(*mode, before.current);
    if (owned) {
      if (SameMode(before.current, normal)) {
        desktop = before;
      } else if (prior && SameDisplay(before, prior->entered) && SameMode(normal, prior->desktop.current)) {
        desktop = prior->desktop;
      } else {
        owned = false;
      }
    }
    const LONG result = call(mode, flags);
    owned = owned && result == DISP_CHANGE_SUCCESSFUL
        && ReadModes(target, entered, normal) && !_wcsicmp(before.name, entered.name)
        && SameMode(normal, desktop.current);
    [[maybe_unused]] bool recorded = false;
    {
      std::lock_guard lock(mutex_);
      --pending_;
      if (!caller.dxvk && result == DISP_CHANGE_SUCCESSFUL && !(flags & CDS_NORESET)) {
        // A real transition owns its own reset, even when the setting is
        // turned back on in the meantime. Never consume the global Ex commit.
        const bool global = caller.extended && !target && !mode && !flags;
        if (global || (target ? !_wcsicmp(target, desktop_.name) : desktop_.primary)) owner_ = {};
        const auto found = std::find_if(native_.begin(), native_.end(), matches);
        if (global) native_.clear();
        else if (mode && (flags & CDS_FULLSCREEN)) {
          std::optional<NativeReceipt> receipt;
          if (owned && generation_ == generation) {
            receipt = NativeReceipt{caller, target != nullptr, desktop, entered};
            recorded = true;
          }
          if (found == native_.end()) native_.push_back({device, receipt});
          else found->receipt = receipt;
        } else if (!flags || !mode) {
          if (found != native_.end()) native_.erase(found);
        }
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (watched) io.TraceNative(caller, flags, mode, observe, owned, recorded, desktop, entered, result);
#endif
    return result;
  }

  std::mutex mutex_;
  uint64_t generation_ = 0;
  unsigned pending_ = 0;
  bool force_ = false;
  bool native_handoff_ = false;
  std::vector<NativeDisplay> native_;
  Caller owner_{};
  bool named_ = false;
  Display desktop_{};
};

namespace wgl {

// Match the embedded Win32 DXVK release resources in memory. The layer can
// be in a different directory, and the module may be unloaded and replaced.
// Avoid disk version APIs and delay-loaded libraries during process attach.
inline bool DxvkModule(HMODULE module) noexcept {
  if (!module) return false;
  // Source's Vulkan renderer ships an older DXVK Native side by side
  // with the system D3D9 runtime. It does not export the D3D8 annotations.
  const bool embedded = module == GetModuleHandleW(L"dxvk_d3d9.dll");
  const bool is_d3d9 = embedded || module == GetModuleHandleW(L"d3d9.dll");
  if (!is_d3d9 && module != GetModuleHandleW(L"dxgi.dll")) return false;
  const auto version = FindResourceW(module, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16));
  if (!version) return false;
  const auto length = SizeofResource(module, version) / sizeof(WCHAR);
  const auto* data = static_cast<const WCHAR*>(LockResource(LoadResource(module, version)));
  if (!data || !length) return false;
  // Include the terminators and the DWORD padding of the String blocks.
  const auto contains = [&](const auto& field) {
    return std::search(data, data + length, std::begin(field), std::end(field)) != data + length;
  };
  if (!contains(L"ProductName\0\0DXVK")) return false;
  if (is_d3d9) {
    if (!contains(L"OriginalFilename\0D3D9.dll") || !GetProcAddress(module, "Direct3DCreate9")
        || !GetProcAddress(module, "Direct3DCreate9Ex")) return false;
    if (embedded) {
      const auto renderer = GetModuleHandleW(L"shaderapivk.dll");
      return renderer && GetProcAddress(renderer, "CreateInterface")
          && contains(L"FileDescription\0\0Direct3D 9 Runtime")
          && GetProcAddress(module, "Direct3D9EnableMaximizedWindowedModeShim");
    }
    // D3D8 delegates to D3D9. Its two DXVK annotation exports are NONAME.
    return GetProcAddress(module, MAKEINTRESOURCEA(28257))
        && GetProcAddress(module, MAKEINTRESOURCEA(28258));
  }
  return contains(L"OriginalFilename\0dxgi.dll") && GetProcAddress(module, "CreateDXGIFactory")
      && GetProcAddress(module, "CreateDXGIFactory1") && GetProcAddress(module, "CreateDXGIFactory2");
}

void Update(const char* section, const char* key, const std::vector<std::string>& values);
bool PreferCopy() noexcept;
BOOL WINAPI ReadExclusive(HWND window) noexcept;
}  // namespace wgl

}  // namespace renodx::addons::dlss5::bridge

#ifdef NR_NEXUS_WGL_FULLSCREEN_HOST
#include <intrin.h>

namespace renodx::addons::dlss5::bridge::wgl {

static WglFullscreen ledger;
static std::atomic_bool eligible{false};
static std::atomic_bool dxvk_host{false};
static std::atomic_bool bridge_enabled{false};
static std::atomic_bool automatic{false};
static std::atomic_bool installed{false};
static std::once_flag installation;
static thread_local bool forwarding = false;

struct Win32 {
  static const char* Tag() noexcept {
    return dxvk_host.load() ? "NR-DXVK-FSE/1" : "NR-WGL-FSE/2";
  }
  const char* tag = Tag();

  template <typename Mode>
  void Pass(WglFullscreen::Native reason, const Mode* mode) const {
    static std::atomic_uint reported{0};
    const auto bit = 1u << static_cast<unsigned>(reason);
    if (reported.fetch_or(bit) & bit) return;
    constexpr const char* NAMES[] = {"origin", "state", "display", "descriptor", "ownership"};
    // Never decode an unrecognized caller's buffer just for diagnostics.
    const auto bytes = reason == WglFullscreen::Native::MODE ? unsigned(mode->dmSize) : 0u;
    reshade::log::message(reshade::log::level::info,
        "%s action=native reason=%s abi=%s descriptor_bytes=%u", tag,
        NAMES[static_cast<unsigned>(reason)], std::is_same_v<Mode, DEVMODEW> ? "W" : "A", bytes);
  }

  bool Read(const WCHAR* name, WglFullscreen::Display& display) const noexcept {
    DEVMODEW normal{};
    const bool ready = WglFullscreen::ReadDesktop(name, display, normal);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!ready) {
      reshade::log::message(reshade::log::level::info,
          "%s display=%ls current=%lux%lu@%lu/%lu saved=%lux%lu@%lu/%lu",
          tag, name ? name : L"(primary)", display.current.dmPelsWidth, display.current.dmPelsHeight,
          display.current.dmDisplayFrequency, display.current.dmBitsPerPel, normal.dmPelsWidth,
          normal.dmPelsHeight, normal.dmDisplayFrequency, normal.dmBitsPerPel);
    }
#endif
    return ready;
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  template <typename Mode>
  void TraceNative(WglFullscreen::Caller caller, DWORD flags, const Mode* mode, bool observe, bool owned, bool recorded,
                   const WglFullscreen::Display& desktop, const WglFullscreen::Display& entered, LONG result) const {
    reshade::log::message(reshade::log::level::info,
        "%s native-handoff caller=%u flags=%08lx abi=%s descriptor=%u requested=%lux%lu observed=%u owned=%u recorded=%u "
        "desktop=%lux%lu@%lu entered=%lux%lu@%lu result=%ld",
        tag, unsigned(caller.module != nullptr), flags, std::is_same_v<Mode, DEVMODEW> ? "W" : "A",
        caller.module && mode ? unsigned(mode->dmSize) : 0u,
        caller.module && mode && mode->dmSize >= offsetof(Mode, dmDisplayFrequency) ? mode->dmPelsWidth : 0ul,
        caller.module && mode && mode->dmSize >= offsetof(Mode, dmDisplayFrequency) ? mode->dmPelsHeight : 0ul,
        unsigned(observe), unsigned(owned), unsigned(recorded),
        desktop.current.dmPelsWidth, desktop.current.dmPelsHeight, desktop.current.dmDisplayFrequency,
        entered.current.dmPelsWidth, entered.current.dmPelsHeight, entered.current.dmDisplayFrequency, result);
  }
  void TraceAdoption(const WglFullscreen::Display& desktop, const WglFullscreen::Display& entered,
                     const WglFullscreen::Display& observed, const WglFullscreen::Display& after,
                     const DEVMODEW& normal) const {
    reshade::log::message(reshade::log::level::info,
        "%s hot-handoff not-transferred desktop=%lux%lu entered=%lux%lu observed=%lux%lu after=%lux%lu registry=%lux%lu",
        tag, desktop.current.dmPelsWidth, desktop.current.dmPelsHeight,
        entered.current.dmPelsWidth, entered.current.dmPelsHeight,
        observed.current.dmPelsWidth, observed.current.dmPelsHeight, after.current.dmPelsWidth, after.current.dmPelsHeight,
        normal.dmPelsWidth, normal.dmPelsHeight);
  }
#endif
  template <typename Mode>
  void Trace(WglFullscreen::Action action, const WglFullscreen::Display& display, const Mode* mode, LONG result) const {
    static std::atomic_uint reported{0};
    const auto bit = 1u << static_cast<unsigned>(action);
    if (reported.fetch_or(bit) & bit) return;
    constexpr const char* NAMES[] = {"virtual-enter", "virtual-leave", "test-failed", "state-changed", "hot-virtual-enter"};
    reshade::log::message(reshade::log::level::info,
        "%s action=%s display=%ls requested=%lux%lu observed=%lux%lu hz=%lu result=%ld", tag,
        NAMES[static_cast<unsigned>(action)], display.name, mode ? mode->dmPelsWidth : 0ul,
        mode ? mode->dmPelsHeight : 0ul, display.current.dmPelsWidth, display.current.dmPelsHeight,
        display.current.dmDisplayFrequency, result);
  }
};

static HMODULE Origin(void* address, bool dxvk) noexcept {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          static_cast<LPCWSTR>(address), &module)) return nullptr;
  if (dxvk) return DxvkModule(module) ? module : nullptr;
  if (module == GetModuleHandleW(nullptr)) return module;
  if (module == GetModuleHandleW(L"SDL2.dll") && GetProcAddress(module, "SDL_CreateWindow")
      && GetProcAddress(module, "SDL_GL_LoadLibrary")) return module;
  return nullptr;
}

template <typename Char, typename Mode, typename Call>
static LONG Dispatch(void* address, bool extended, const Char* name, Mode* mode, HWND window, DWORD flags,
                     void* parameter, Call original) {
  if (forwarding || !installed.load() || (flags & CDS_TEST)) return original(mode, flags);
  const DWORD previous = GetLastError();
  const bool dxvk = dxvk_host.load();
  if (dxvk && (!extended || !std::is_same_v<Mode, DEVMODEW> || !name || !mode || window || parameter
               || flags != CDS_FULLSCREEN)) return original(mode, flags);
  DWORD error = previous;
  WCHAR device[CCHDEVICENAME]{};
  if (name) {
    // GDI display identifiers are ASCII in either ABI. Keep unsupported
    // spellings and private display driver calls entirely on the native path.
    size_t i = 0;
    for (; i < CCHDEVICENAME && name[i] && static_cast<unsigned>(name[i]) <= 127; ++i) {
      device[i] = static_cast<WCHAR>(name[i]);
    }
    if (!i || i == CCHDEVICENAME || name[i]) return original(mode, flags);
  }
  const WglFullscreen::Caller caller{Origin(address, dxvk), extended, std::is_same_v<Mode, DEVMODEW>, dxvk};
  if (dxvk) {
    // Win32WsiDriver::setWindowMode constructs exactly these fields. Never
    // consume its registry-derived restores, global commits or other callers.
    constexpr DWORD FIELDS = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    if (!caller.module || mode->dmSize != sizeof(DEVMODEW) || mode->dmDriverExtra || !mode->dmBitsPerPel
        || (mode->dmFields & ~DM_DISPLAYFREQUENCY) != FIELDS) {
      SetLastError(previous);
      return original(mode, flags);
    }
  }
  Win32 io;
  const auto invoke = [&](Mode* request, DWORD options) {
    // USER32 may implement a non-Ex or ANSI call via another entry point.
    forwarding = true;
    SetLastError(previous);
    const LONG status = original(request, options);
    error = GetLastError();
    forwarding = false;
    return status;
  };
  const LONG status = ledger.Change(caller, name ? device : nullptr, mode, flags, window, parameter, io, invoke);
  SetLastError(error);
  return status;
}

template <typename Mode>
static LONG WINAPI Change(Mode* mode, DWORD flags) {
  const auto original = reshade::hooks::call(&Change<Mode>);
  return Dispatch(_ReturnAddress(), false, static_cast<LPCWSTR>(nullptr), mode, nullptr, flags, nullptr,
                  [original](Mode* request, DWORD options) { return original(request, options); });
}

template <typename Char, typename Mode>
static LONG WINAPI ChangeEx(const Char* name, Mode* mode, HWND window, DWORD flags, void* parameter) {
  const auto original = reshade::hooks::call(&ChangeEx<Char, Mode>);
  return Dispatch(_ReturnAddress(), true, name, mode, window, flags, parameter,
                  [=](Mode* request, DWORD options) { return original(name, request, window, options, parameter); });
}

static void Install() {
  const HMODULE user = GetModuleHandleW(L"user32.dll");
  if (!user) return;
  const auto add = [user](const char* name, auto replacement) {
    auto* target = reinterpret_cast<void*>(GetProcAddress(user, name));
    return target && !reshade::hooks::is_hooked(target)
        && reshade::hooks::install(name, target, reinterpret_cast<void*>(replacement), true);
  };
  const bool complete = (dxvk_host.load() || (add("ChangeDisplaySettingsA", &Change<DEVMODEA>)
      && add("ChangeDisplaySettingsW", &Change<DEVMODEW>)
      && add("ChangeDisplaySettingsExA", &ChangeEx<char, DEVMODEA>)))
      && add("ChangeDisplaySettingsExW", &ChangeEx<WCHAR, DEVMODEW>);
  // Even a partially installed set must stay transparent and owned by
  // ReShade's normal uninstall path. No additional module lifetime pins.
  installed.store(reshade::hook::apply_queued_actions() && complete);
}

BOOL WINAPI ReadExclusive(HWND window) noexcept { return ledger.OwnsWindow(window); }

bool AdoptExclusive(HWND window) noexcept {
  Win32 io;
  const auto original = reshade::hooks::call(&ChangeEx<WCHAR, DEVMODEW>);
  return ledger.AdoptNative(window, io, [&](const WCHAR* name, DEVMODEW* mode) {
    const auto error = GetLastError();
    forwarding = true;
    const auto result = original(name, mode, nullptr, 0, nullptr);
    forwarding = false;
    SetLastError(error);
    return result;
  });
}

bool PreferCopy() noexcept {
  return bridge_enabled.load() && !dxvk_host.load() && ledger.Forced() && (!automatic.load() || ledger.Owned());
}

void Update(const char* section, const char* key, const std::vector<std::string>& values) {
  if (!eligible.load() || !section || !key || std::strcmp(section, WglFullscreen::SECTION)
      || std::strcmp(key, WglFullscreen::KEY)) return;
  automatic.store(values.size() == 1 && values.front() == "2");
  const bool force = WglFullscreen::Enabled(values) || automatic.load();
  if (force) std::call_once(installation, Install);
  ledger.Configure(force && installed.load());
  if (force || installed.load()) {
    reshade::log::message(reshade::log::level::info, dxvk_host.load()
                              ? "NR-DXVK-FSE/1 policy=%u installed=%u"
                              : "NR-WGL-FSE/2 policy=%u installed=%u",
                          unsigned(force), unsigned(installed.load()));
  }
}

template <typename Config>
static void Attach(const Config& config, bool dxvk = false) {
  if (GetProcAddress(GetModuleHandleW(nullptr), "NexusReadSourceIdentityV1")) return;
  std::vector<std::string> enabled;
  config.get("NR-Nexus-Bridge", "Enabled", enabled);
  bridge_enabled.store(enabled.empty() || WglFullscreen::Enabled(enabled));
  std::vector<std::string> values;
  if (!config.get(WglFullscreen::SECTION, WglFullscreen::KEY, values)) {
    if (config.get("NR-Nexus-Bridge", "SourceBorderless", values)) {
      values = {WglFullscreen::Enabled(values) ? "1" : "0"};
    } else {
      std::vector<std::string> windowed;
      values = {config.get("NR-Nexus-Bridge", "SourceWindowed", windowed) ? "0" : "2"};
    }
  }
  dxvk_host.store(dxvk);
  eligible.store(true);
  Update(WglFullscreen::SECTION, WglFullscreen::KEY, values);
}

template <typename Config>
static void AttachDxvk(const Config& config) {
  if (DxvkModule(GetModuleHandleW(L"d3d9.dll")) || DxvkModule(GetModuleHandleW(L"dxgi.dll"))) {
    Attach(config, true);
  }
}

}  // namespace renodx::addons::dlss5::bridge::wgl
#endif
