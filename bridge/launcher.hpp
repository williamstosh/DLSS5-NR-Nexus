/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include "carrier_environment.hpp"
#include "protocol.hpp"

namespace renodx::addons::dlss5::bridge {

// ReShade can put the frontend under the game's relative AddonPath. Prefer
// the carrier beside it. Only fall back to the game directory if this add-on
// is actually in that tree. Never search the working directory or PATH.
inline std::filesystem::path CarrierDirectory(const std::filesystem::path& addon,
                                               const std::filesystem::path& game) {
  const auto local = addon.parent_path() / L"NR-Nexus-Carrier";
  const auto root = game.parent_path();
  if (root.empty() || root == addon.parent_path() || std::filesystem::exists(local)) return local;
  const auto relative = addon.parent_path().lexically_relative(root);
  if (relative.empty() || relative.is_absolute() || *relative.begin() == L"..") return local;
  return root / L"NR-Nexus-Carrier";
}

class DepthSend12;

struct Channel {
  template <class T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  // Only the producer records here. After retirement its launcher owns the
  // pending GPU work. Never retain a game's back buffer across ResizeBuffers.
  struct Copy12 {
    ComPtr<ID3D12Resource> texture;
    ComPtr<ID3D12Fence> ready;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12CommandQueue> recovery;
    uint64_t value = 0;
  };

  OwnedHandle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(LayoutSession), nullptr)};
  OwnedHandle stop{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  OwnedHandle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
  OwnedHandle processor;
  std::atomic<HANDLE> depth_recipient{nullptr};
  MappedSession session;
  SceneSlot* extra = nullptr;  // Part of the same mapping, same slot owner.
  SceneLayout* layouts = nullptr;
  HMODULE module = nullptr;
  std::array<OwnedHandle, 2 * SLOT_COUNT> exports;
  std::array<Copy12, SLOT_COUNT> copies;
  std::shared_ptr<DepthSend12> depth12;
  std::atomic<bool> retired{false};
  // Reserve before starting a thread. During a resize storm, a slow exit
  // must not queue a worker and another set of textures for every generation.
  static inline std::atomic_flag active{};
  static inline std::shared_mutex lifetime;

  // A depth plane can first be requested long after process creation. Keep the
  // original child handle alive across a concurrent exit, never reopen a PID.
  HRESULT ShareDepth(HANDLE texture, uint64_t* value) const noexcept {
    const HANDLE child = depth_recipient.load(std::memory_order_acquire);
    if (!child || !texture || !value) return E_INVALIDARG;
    HANDLE remote = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), texture, child, &remote, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
      return HRESULT_FROM_WIN32(GetLastError());
    }
    *value = reinterpret_cast<uintptr_t>(remote);
    return S_OK;
  }

  void Retire() noexcept {
    retired.store(true, std::memory_order_release);
    retired.notify_one();
    SetEvent(stop.get());
  }

  void Drain() noexcept {
    // The child can exit independently, even before the first Execute. Its
    // exit and the watchdog stop event are not a handoff from the producer.
    retired.wait(false, std::memory_order_acquire);
    for (auto& copy : copies) {
      if (!copy.value || copy.ready->GetCompletedValue() >= copy.value) continue;
      if (copy.recovery) {
        // Signal failed *after* ExecuteCommandLists. Mark the same queue
        // with a private fence. Never release an in-flight allocator merely
        // because an allocation failed or a wait timed out.
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12Fence> tail;
        while (copy.ready->GetCompletedValue() < copy.value) {
          if (!device) copy.recovery->GetDevice(IID_PPV_ARGS(&device));
          if (device && FAILED(device->GetDeviceRemovedReason())) break;
          if (device && !tail) device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&tail));
          if (tail && SUCCEEDED(copy.recovery->Signal(tail.Get(), 1))) {
            copy.ready = std::move(tail);
            copy.value = 1;
            break;
          }
          Sleep(250);
        }
        if (device && FAILED(device->GetDeviceRemovedReason())) continue;
      }
      OwnedHandle done(CreateEventW(nullptr, FALSE, FALSE, nullptr));
      if (done && FAILED(copy.ready->SetEventOnCompletion(copy.value, done.get()))) done.reset();
      while (copy.ready->GetCompletedValue() < copy.value) {
        if (!done) {
          Sleep(16);
        } else if (WaitForSingleObject(done.get(), 1000) == WAIT_FAILED) {
          done.reset();
        }
      }
    }
    copies = {};
  }

  static DWORD WINAPI Run(void* context) noexcept {
    HMODULE hold = nullptr;
    {
      std::unique_ptr<std::shared_ptr<Channel>> owner(static_cast<std::shared_ptr<Channel>*>(context));
      auto& self = **owner;
      hold = self.module;
      auto& page = *self.session;
      std::unique_lock lock(lifetime);
      try {
        if (WaitForSingleObject(self.stop.get(), 0) == WAIT_TIMEOUT) {
          const auto start = [&]() -> HRESULT {
            const auto image = [](HMODULE module) -> std::filesystem::path {
              std::wstring path(32768, L'\0');
              const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
              if (!length || length >= path.size()) return {};
              path.resize(length);
              return path;
            };
            const auto addon = image(hold);
            if (addon.empty()) return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
            const auto directory = CarrierDirectory(addon, image(nullptr));
            const auto executable = directory / L"nexus-carrier.exe";

            // Restrict inheritance to these private objects. A sibling process,
            // including a second game, cannot discover this session by name.
            std::array<OwnedHandle, 4 + 2 * SLOT_COUNT> inherited;
            std::array<HANDLE, 4 + 2 * SLOT_COUNT> list{};
            size_t count = 0;
            auto duplicate = [&](HANDLE source, uint64_t* out, DWORD access = 0) {
              HANDLE handle = nullptr;
              if (!DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), &handle,
                                   access, TRUE, access ? 0 : DUPLICATE_SAME_ACCESS)) return false;
              inherited[count].reset(handle);
              list[count++] = handle;
              *out = reinterpret_cast<uintptr_t>(handle);
              return true;
            };
            auto& route = page.route;
            uint64_t mapping = 0;
            if (!duplicate(self.mapping.get(), &mapping)
                || !duplicate(GetCurrentProcess(), &route.source, SYNCHRONIZE | PROCESS_QUERY_INFORMATION)
                || !duplicate(self.stop.get(), &route.stop, SYNCHRONIZE)
                || !duplicate(self.wake.get(), &route.wake, SYNCHRONIZE)) return HRESULT_FROM_WIN32(GetLastError());
            for (uint32_t i = 0; i < SLOT_COUNT; ++i) {
              if (!duplicate(self.exports[2 * i].get(), &route.textures[i])
                  || !duplicate(self.exports[2 * i + 1].get(), &route.fences[i])) return HRESULT_FROM_WIN32(GetLastError());
            }
            if (!ValidRoute(route)) return E_INVALIDARG;

            OwnedHandle job(CreateJobObjectW(nullptr, nullptr));
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
              return HRESULT_FROM_WIN32(GetLastError());
            }
            SIZE_T bytes = 0;
            InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
            std::vector<std::byte> storage(bytes);
            STARTUPINFOEXW startup{};
            startup.StartupInfo.cb = sizeof(startup);
            startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
            if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 2, 0, &bytes)) {
              return HRESULT_FROM_WIN32(GetLastError());
            }
            const std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)> attributes(
                startup.lpAttributeList, DeleteProcThreadAttributeList);
            HANDLE job_handle = job.get();
            if (!UpdateProcThreadAttribute(attributes.get(), 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                           list.data(), count * sizeof(HANDLE), nullptr, nullptr)
                || !UpdateProcThreadAttribute(attributes.get(), 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                               &job_handle, sizeof(job_handle), nullptr, nullptr)) {
              return HRESULT_FROM_WIN32(GetLastError());
            }
            PROCESS_INFORMATION child{};
            std::wstring command = L"\"" + executable.native() + L"\" --session " + std::to_wstring(mapping);
            if (WaitForSingleObject(self.stop.get(), 0) != WAIT_TIMEOUT) return S_FALSE;
            auto environment = CarrierEnvironment();
            if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                                EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                                environment.empty() ? nullptr : environment.data(), directory.c_str(), &startup.StartupInfo, &child)) {
              return HRESULT_FROM_WIN32(GetLastError());
            }
            for (auto& handle : inherited) handle.reset();
            for (auto& handle : self.exports) handle.reset();
            CloseHandle(child.hThread);
            auto& process = self.processor;
            process.reset(child.hProcess);
            if (SceneChannel(route)) self.depth_recipient.store(process.get(), std::memory_order_release);
            InterlockedExchange(&page.processor_pid, child.dwProcessId);
            const HANDLE watching[] = {process.get(), self.stop.get()};
            LONG previous = page.heartbeat;
            LONG attempts = page.attempted;
            LONG presented = page.presented;
            ULONGLONG changed = GetTickCount64();
            ULONGLONG progress = changed;
            bool foreground_granted = false;
            for (;;) {
              const DWORD wait = WaitForMultipleObjects(2, watching, FALSE, 500);
              if (wait == WAIT_OBJECT_0) {
                DWORD code = 0;
                if (page.status < static_cast<LONG>(Status::STOPPED)) {
                  GetExitCodeProcess(process.get(), &code);
                  page.Report(Status::STOPPED, code ? HRESULT_FROM_WIN32(code) : E_ABORT);
                }
                return S_OK;
              }
              const auto now = GetTickCount64();
              const LONG current = page.heartbeat;
              if (current != previous) {
                previous = current;
                changed = now;
              }
              // A responsive message pump can still be stuck on GPU or
              // presentation pacing. Only count uninterrupted demand from
              // the foreground game, not a paused game or menu redraws.
              const auto source = reinterpret_cast<HWND>(static_cast<uintptr_t>(route.source_window));
              const auto foreground = GetForegroundWindow();
              if (!page.editing) {
                foreground_granted = false;
              } else if (!foreground_granted && foreground == GetAncestor(source, GA_ROOT)
                         && !IsIconic(foreground) && IsWindowVisible(source)) {
                // The Carrier has an explicit editing request from its
                // menu. The foreground source permits only its own child.
                foreground_granted = AllowSetForegroundWindow(child.dwProcessId) != FALSE;
              } else if (!foreground_granted && foreground) {
                // The editor already received focus, or the user left the
                // session. Never arrange a later transfer on their behalf.
                foreground_granted = true;
              }
              const LONG next_attempts = page.attempted;
              const LONG next_presented = page.presented;
              if (page.status != static_cast<LONG>(Status::RUNNING) || page.editing
                  || next_attempts == attempts || next_presented != presented || !foreground
                  || GetAncestor(source, GA_ROOT) != foreground || IsIconic(foreground) || !IsWindowVisible(source)) {
                progress = now;
              }
              attempts = next_attempts;
              presented = next_presented;
              const auto timeout = presented ? 10000u : 30000u;
              if (wait == WAIT_TIMEOUT && now - changed < timeout && now - progress < timeout) continue;

              const bool stalled = wait != WAIT_OBJECT_0 + 1;
              if (stalled) {
                page.Report(Status::UNRESPONSIVE, HRESULT_FROM_WIN32(ERROR_TIMEOUT));
                SetEvent(self.stop.get());
              }
              if (WaitForSingleObject(process.get(), 3000) != WAIT_OBJECT_0) {
                // This private job contains only the child tree we just created.
                job.reset();
                WaitForSingleObject(process.get(), INFINITE);
              }
              if (stalled) page.Report(Status::UNRESPONSIVE, HRESULT_FROM_WIN32(ERROR_TIMEOUT));
              return S_OK;
            }
          };
          if (const HRESULT result = start(); FAILED(result)) page.Report(Status::LAUNCH_FAILED, result);
        }
      } catch (...) {
        page.Report(Status::LAUNCH_FAILED, E_FAIL);
      }
      self.exports = {};
      self.Drain();
      active.clear(std::memory_order_release);
    }
    FreeLibraryAndExitThread(hold, 0);
  }

  template <class Initialize>
  static std::shared_ptr<Channel> Open(const Route& description, const std::array<CaptureSlot, SLOT_COUNT>& shared,
                                       Initialize initialize) {
    auto channel = std::make_shared<Channel>();
    if (!channel->mapping || !channel->stop || !channel->wake) return {};
    auto* address = MapViewOfFile(channel->mapping.get(), FILE_MAP_WRITE | FILE_MAP_READ, 0, 0, sizeof(LayoutSession));
    if (!address) return {};
    auto* mapped = ::new (address) LayoutSession{};
    channel->session.reset(&mapped->shared.base);
    channel->extra = mapped->shared.extra.data();
    channel->layouts = mapped->layouts.data();
    channel->session->route = description;
    initialize(channel->session->source_tuning);
    channel->session->fullscreen.preference = static_cast<LONG>(fullscreen_mode.load(std::memory_order_relaxed));
    auto& route = channel->session->route;
    route.source_pid = GetCurrentProcessId();
    route.source_space = CurrentAddressSpace();
    route.size = sizeof(Session);
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    route.frequency = frequency.QuadPart;
    size_t index = 0;
    for (const auto& slot : shared) {
      for (const auto handle : {slot.texture_handle, slot.ready_handle}) {
        HANDLE local = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &local, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
          return {};
        }
        channel->exports[index++].reset(local);
      }
    }
    auto context = std::make_unique<std::shared_ptr<Channel>>(channel);
    if (active.test_and_set(std::memory_order_acquire)) return {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Run), &channel->module)) {
      active.clear(std::memory_order_release);
      return {};
    }
    const auto thread = CreateThread(nullptr, 0, Run, context.get(), 0, nullptr);
    if (!thread) {
      FreeLibrary(channel->module);
      active.clear(std::memory_order_release);
      return {};
    }
    context.release();
    CloseHandle(thread);
    return channel;
  }
};

}  // namespace renodx::addons::dlss5::bridge
