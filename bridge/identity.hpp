/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <type_traits>
#include <utility>

#if defined(NR_NEXUS_DEV_CONTROL)
#include <atomic>

#include "../temporal/dev_xefg_stage_timing.hpp"
#pragma comment(lib, "advapi32.lib")
#endif

#pragma comment(lib, "user32.lib")

struct IDXGISwapChain3;

namespace renodx::addons::dlss5::bridge {

// Local to the carrier EXE and its two x64 consumers. The IPC transport owns
// frame delivery. A DLL reads one copy here, never a pointer into its mapping.
struct SourceIdentity {
  uint32_t source_pid = 0, source_bits = 0;
  uint64_t source_window = 0, output_window = 0;
  uint64_t generation = 0, sequence = 0;
  int64_t source_qpc = 0, input_qpc = 0;
  uint32_t editing = 0, redraw = 0, visible = 0, input_ping = 0;
  uint64_t display_epoch = 0;
  uint32_t publisher_thread = 0;
  uint32_t carrier_queue_limit = 0;  // Application-chain readback, zero if unavailable.
};
static_assert(std::is_trivially_copyable_v<SourceIdentity> && sizeof(SourceIdentity) == 88);

// The Carrier borrows its own application chain for the duration of each
// local query. Only the physical DXGI identity is used as an ETW correlation
// key. Neither this call nor its result is part of the cross-process mapping.
struct DirectStamp {
  uint64_t physical = 0, registration = 0, fg_revision = 0;
  uint64_t generation = 0, display_epoch = 0, sequence = 0;
  bool operator==(const DirectStamp&) const = default;

  bool Matches(const SourceIdentity& frame) const noexcept {
    return physical && registration && fg_revision && generation && display_epoch && sequence
        && generation == frame.generation && display_epoch == frame.display_epoch && sequence == frame.sequence
        && frame.visible && !frame.editing && !frame.redraw;
  }
};
static_assert(std::is_trivially_copyable_v<DirectStamp> && sizeof(DirectStamp) == 48);
using QueryCarrierDirect = BOOL(WINAPI*)(uint32_t, IDXGISwapChain3*, DirectStamp*) noexcept;

// Local Carrier EXE/add-on menu exchange, independent of source frame IPC.
enum class CarrierMenuCommand : uint32_t { QUERY, OPEN_FLOATING, CLOSE };
enum class CarrierMenuState : uint32_t { CLOSED, FLOATING, HOST };
using ExchangeCarrierMenu = CarrierMenuState(WINAPI*)(CarrierMenuCommand) noexcept;

#if defined(NR_NEXUS_CARRIER_HOST)
namespace internal {
struct SourcePublication {
  std::shared_mutex mutex;
  SourceIdentity source;
};
inline SourcePublication publication;
}  // namespace internal

inline uint64_t PublishSourceIdentity(const SourceIdentity& source, bool rebound = false) noexcept {
  auto& state = internal::publication;
  std::unique_lock lock(state.mutex);
  auto& previous = state.source;
  const bool changed = rebound || previous.source_pid != source.source_pid || previous.source_window != source.source_window
      || previous.output_window != source.output_window || previous.generation != source.generation
      || previous.visible != source.visible || previous.redraw != source.redraw || previous.editing != source.editing
      || previous.sequence > source.sequence;
  const auto epoch = previous.display_epoch + static_cast<uint64_t>(changed);
  previous = source;
  previous.display_epoch = epoch;
  previous.publisher_thread = GetCurrentThreadId();
  return epoch;
}

extern "C" __declspec(dllexport) BOOL WINAPI NexusReadSourceIdentityV1(uint32_t size, SourceIdentity* copy) noexcept {
  if (!copy || size != sizeof(SourceIdentity)) return FALSE;
  auto& state = internal::publication;
  std::shared_lock lock(state.mutex);
  if (!state.source.source_pid) return FALSE;
  *copy = state.source;
  return TRUE;
}
#endif

namespace internal {
using ReadIdentity = BOOL(WINAPI*)(uint32_t, SourceIdentity*);
inline ReadIdentity CarrierReader() noexcept {
  // The main module cannot unload. Do not search loaded add-ons or the DLL path.
  static const auto read = std::bit_cast<ReadIdentity>(GetProcAddress(GetModuleHandleW(nullptr), "NexusReadSourceIdentityV1"));
  return read;
}
}  // namespace internal

inline bool IsCarrierProcess() noexcept { return internal::CarrierReader() != nullptr; }

inline std::optional<SourceIdentity> ReadSourceIdentity() noexcept {
  const auto read = internal::CarrierReader();
  SourceIdentity copy{};
  if (!read || !read(sizeof(copy), &copy) || !copy.source_pid || copy.source_pid == GetCurrentProcessId()
      || (copy.source_bits != 32 && copy.source_bits != 64) || !copy.generation
      || !copy.source_window || !copy.output_window) return {};
  DWORD game = 0, output = 0;
  if (!GetWindowThreadProcessId(reinterpret_cast<HWND>(static_cast<uintptr_t>(copy.source_window)), &game)
      || game != copy.source_pid
      || !GetWindowThreadProcessId(reinterpret_cast<HWND>(static_cast<uintptr_t>(copy.output_window)), &output)
      || output != GetCurrentProcessId()) return {};
  if (copy.input_qpc < 0 || copy.input_qpc > copy.source_qpc) copy.input_qpc = 0;
  return copy;
}

inline bool OutputInForeground(HWND window, const SourceIdentity& frame) noexcept {
  const auto foreground = GetForegroundWindow();
  if (frame.output_window != reinterpret_cast<uintptr_t>(window) || !frame.visible || !frame.sequence
      || frame.editing || frame.redraw || !foreground || !IsWindowVisible(window) || IsIconic(window)) return false;
  const auto source = reinterpret_cast<HWND>(static_cast<uintptr_t>(frame.source_window));
  return foreground == GetAncestor(source, GA_ROOT) && IsWindowVisible(source) && !IsIconic(foreground);
}

inline bool OutputInForeground(HWND window) noexcept {
  if (!IsCarrierProcess()) return GetForegroundWindow() == window;
  const auto frame = ReadSourceIdentity();
  return frame && OutputInForeground(window, *frame);
}

inline bool HotkeyForeground() noexcept {
  if (!IsCarrierProcess()) {
    DWORD foreground = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
    return foreground == GetCurrentProcessId();
  }
  const auto frame = ReadSourceIdentity();
  if (!frame) return false;
  const auto output = reinterpret_cast<HWND>(static_cast<uintptr_t>(frame->output_window));
  // An editor redraw can process shortcuts while the game is paused, but
  // only after the Carrier's own output actually received the focus.
  if (frame->editing) {
    return frame->visible && frame->sequence && GetForegroundWindow() == output
        && IsWindowVisible(output) && !IsIconic(output);
  }
  return OutputInForeground(output, *frame);
}

// DRS accepts at most NVAPI_UNICODE_STRING_MAX characters and uses forward
// slashes. Only the verified game's image may be queried as a second profile.
inline bool DriverImagePath(DWORD pid, wchar_t* path, DWORD capacity) noexcept {
  if (!pid || !path || !capacity) return false;
  DWORD length = capacity;
  if (pid == GetCurrentProcessId()) {
    length = GetModuleFileNameW(nullptr, path, capacity);
  } else {
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!process) return false;
    const auto source = ReadSourceIdentity();
    const bool found = source && source->source_pid == pid && WaitForSingleObject(process, 0) == WAIT_TIMEOUT
        && QueryFullProcessImageNameW(process, 0, path, &length);
    CloseHandle(process);
    if (!found) return false;
  }
  if (!length || length >= capacity) return false;
  std::replace(path, path + length, L'\\', L'/');
  return true;
}

// A private WM_NULL is echoed only when the game's own message pump removes
// it. A normal input timestamp cannot acknowledge a Streamline probe.
inline constexpr WPARAM CARRIER_PING = 0x4E525850u;

namespace internal {
// Some sessions cannot register another DLL-backed hook (ERROR_MOD_NOT_FOUND).
// A thread-local hook with null hMod does not take a USER32 module reference.
// In that case keep one reference per owning UI thread, shared across swapchain
// recreation. Its exit is a safe retirement point even for a callback blocked
// inside another hook when the add-on was detached from a different thread.
struct ObserverThread {
  static inline std::mutex mutex;
  static inline ObserverThread* head = nullptr;
  ObserverThread* next = nullptr;
  DWORD id = 0;
  HANDLE thread = nullptr;
  HMODULE module = nullptr;
  PTP_WAIT wait = nullptr;

  static void CALLBACK Retire(PTP_CALLBACK_INSTANCE instance, void* context, PTP_WAIT, TP_WAIT_RESULT) noexcept {
    auto* entry = static_cast<ObserverThread*>(context);
    {
      std::lock_guard lock(mutex);
      auto** link = &head;
      while (*link != entry) link = &(*link)->next;
      *link = entry->next;
    }
    FreeLibraryWhenCallbackReturns(instance, entry->module);
    CloseThreadpoolWait(entry->wait);
    CloseHandle(entry->thread);
    delete entry;
  }

  static HHOOK Install(HOOKPROC callback, DWORD thread_id) noexcept {
    std::lock_guard lock(mutex);
    for (auto* entry = head; entry; entry = entry->next) {
      if (entry->id == thread_id && WaitForSingleObject(entry->thread, 0) == WAIT_TIMEOUT) {
        return SetWindowsHookExW(WH_GETMESSAGE, callback, nullptr, thread_id);
      }
    }
    auto* entry = new (std::nothrow) ObserverThread{.id = thread_id};
    if (!entry) return nullptr;
    entry->thread = OpenThread(SYNCHRONIZE | THREAD_QUERY_LIMITED_INFORMATION, FALSE, thread_id);
    if (entry->thread && GetProcessIdOfThread(entry->thread) == GetCurrentProcessId()
        && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(callback), &entry->module)) {
      entry->wait = CreateThreadpoolWait(Retire, entry, nullptr);
      if (entry->wait) {
        if (const auto hook = SetWindowsHookExW(WH_GETMESSAGE, callback, nullptr, thread_id)) {
          entry->next = head;
          head = entry;
          SetThreadpoolWait(entry->wait, entry->thread, nullptr);
          return hook;
        }
      }
    }
    const auto error = GetLastError();
    if (entry->wait) CloseThreadpoolWait(entry->wait);
    if (entry->module) FreeLibrary(entry->module);
    if (entry->thread) CloseHandle(entry->thread);
    delete entry;
    SetLastError(error);
    return nullptr;
  }
};
}  // namespace internal

inline HHOOK RegisterInputObserver(HOOKPROC callback, DWORD thread) noexcept {
  // UnhookWindowsHookEx can return with another thread still inside
  // CallNextHookEx. Give USER32 the owning DLL so its hook dispatch keeps
  // the code mapped through that return, without pinning the DLL forever.
  HMODULE module = nullptr;
  if (!thread || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(callback), &module)) return nullptr;
  if (module == GetModuleHandleW(nullptr)) module = nullptr;
  const auto hook = SetWindowsHookExW(WH_GETMESSAGE, callback, module, thread);
  if (hook || !module || GetLastError() != ERROR_MOD_NOT_FOUND) return hook;
  return internal::ObserverThread::Install(callback, thread);
}

class SourceInput {
 public:
  SourceInput() = default;
  SourceInput(const SourceInput&) = delete;
  SourceInput& operator=(const SourceInput&) = delete;
  ~SourceInput() { Detach(); }

  bool Attach(HWND source) noexcept {
    DWORD pid = 0;
    const DWORD thread = GetWindowThreadProcessId(source, &pid);
    {
      std::shared_lock lock(mutex_);
      if (source && source == window_ && thread && thread == thread_ && pid == GetCurrentProcessId()) return true;
    }
    Detach();
    if (!thread || pid != GetCurrentProcessId()) return false;
    std::unique_lock lock(mutex_);
    if (owner_) return false;
    hook_ = RegisterInputObserver(Observe, thread);
#if defined(NR_NEXUS_DEV_CONTROL)
    attach_error_ = hook_ ? ERROR_SUCCESS : GetLastError();
    reported_removal_.store(-1, std::memory_order_relaxed);
#endif
    if (!hook_) return false;
    window_ = source;
    thread_ = thread;
    owner_ = this;
    return true;
  }

  void Detach() noexcept {
    HHOOK hook = nullptr;
    {
      std::unique_lock lock(mutex_);
      if (owner_ != this) return;
      owner_ = nullptr;
      window_ = nullptr;
      thread_ = 0;
      last_ = {};
      hook = std::exchange(hook_, nullptr);
    }
    UnhookWindowsHookEx(hook);
  }

  struct Observation {
    int64_t input_qpc = 0, ping_qpc = 0;
    uint32_t input_ping = 0;
  };

  Observation Latest(int64_t source_qpc) const noexcept {
    std::shared_lock lock(mutex_);
#if defined(NR_NEXUS_DEV_CONTROL)
    // Snapshot at trace start and on a new ticket, never once per frame.
    const auto reported = reported_removal_.load(std::memory_order_relaxed);
    const int64_t removal = owner_ == this ? last_.ping_qpc : -2;
    if (!temporal_backend::xefg_stage_timing::Enabled()) {
      if (reported != -1) reported_removal_.store(-1, std::memory_order_relaxed);
    } else if (reported != removal && reported_removal_.exchange(removal, std::memory_order_relaxed) != removal) {
      TraceLoggingWrite(temporal_backend::xefg_stage_timing::Provider(), "BridgeInputStatus", TraceLoggingLevel(5),
          TraceLoggingBool(owner_ == this, "Owner"), TraceLoggingUInt32(attach_error_, "Error"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(window_), "SourceWindow"), TraceLoggingUInt32(thread_, "SourceThread"),
          TraceLoggingUInt32(last_.input_ping, "Ticket"), TraceLoggingInt64(last_.ping_qpc, "RemovalQpc"),
          TraceLoggingInt64(source_qpc, "SourceQpc"));
    }
#endif
    if (owner_ != this) return {};
    auto result = last_;
    // A DX9/10 transfer may finish after the next input has already arrived.
    if (result.input_qpc > source_qpc) result.input_qpc = 0;
    if (result.ping_qpc > source_qpc) {
      result.input_ping = 0;
      result.ping_qpc = 0;
    }
    return result;
  }

 private:
  static inline std::shared_mutex mutex_;
  static inline SourceInput* owner_ = nullptr;
  HWND window_ = nullptr;
  DWORD thread_ = 0;
  HHOOK hook_ = nullptr;
  Observation last_;
#if defined(NR_NEXUS_DEV_CONTROL)
  DWORD attach_error_ = ERROR_SUCCESS;
  mutable std::atomic<int64_t> reported_removal_{-1};
#endif

  static LRESULT CALLBACK Observe(int code, WPARAM flags, LPARAM data) noexcept {
    if (code == HC_ACTION && flags == PM_REMOVE) {
      const auto& message = *reinterpret_cast<const MSG*>(data);
      const bool ping = message.message == WM_NULL && message.wParam == CARRIER_PING && message.lParam != 0;
      const bool input = message.message == WM_INPUT || message.message == WM_KEYDOWN
          || message.message == WM_MOUSEMOVE || message.message == WM_LBUTTONDOWN
          || message.message == WM_RBUTTONDOWN || message.message == WM_MOUSEWHEEL;
      if ((ping || input) && message.hwnd && GetForegroundWindow() == GetAncestor(message.hwnd, GA_ROOT)) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        std::unique_lock lock(mutex_);
        auto* owner = owner_;
        if (owner && owner->thread_ == GetCurrentThreadId() && owner->window_ == message.hwnd) {
          if (ping) {
            owner->last_.ping_qpc = now.QuadPart;
            owner->last_.input_ping = static_cast<uint32_t>(message.lParam);
#if defined(NR_NEXUS_DEV_CONTROL)
            if (temporal_backend::xefg_stage_timing::Enabled()) {
              TraceLoggingWrite(temporal_backend::xefg_stage_timing::Provider(), "BridgeInputRelay", TraceLoggingLevel(5),
                  TraceLoggingBool(true, "Relay"), TraceLoggingUInt32(static_cast<uint32_t>(flags), "Flags"),
                  TraceLoggingUInt64(reinterpret_cast<uintptr_t>(message.hwnd), "SourceWindow"),
                  TraceLoggingUInt32(owner->last_.input_ping, "Ticket"), TraceLoggingBool(true, "Foreground"),
                  TraceLoggingInt64(now.QuadPart, "RemovalQpc"));
            }
#endif
          } else {
            owner->last_.input_qpc = now.QuadPart;
          }
        }
      }
    }
    return CallNextHookEx(nullptr, code, flags, data);
  }
};

}  // namespace renodx::addons::dlss5::bridge
