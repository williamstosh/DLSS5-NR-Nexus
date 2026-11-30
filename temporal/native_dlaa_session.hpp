/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "native_dlaa_bridge_dx11.hpp"
#include "native_dlaa_prepare_owner.hpp"

namespace renodx::addons::dlss5::native_dlaa {

struct SessionStartupDx12 {
  ID3D12Device* device = nullptr;
  // Non-null only for an observed, exact game device with a live public
  // Core session. It is never inferred merely from an image being loaded.
  HMODULE game_core = nullptr;
  bool owns_device_startup = false;
  std::filesystem::path application_data;
  DeviceIdentityDx12 identify_device = nullptr;
  bool (*may_initialize)() = nullptr;
  bool keep_initialized_device = false;
};

class SessionDx12 final : public std::enable_shared_from_this<SessionDx12> {
  std::mutex mutex_;
  RuntimeDx12* runtime_ = nullptr;
  HMODULE retained_game_core_ = nullptr;
  Status status_{.result = Result::BUSY, .reason = "official_sr_preparing"};
  std::atomic<const char*> startup_progress_{"official_sr_preparing"};
  bool started_ = false;
  bool retired_ = false;

  static void Close(RuntimeDx12* runtime, HMODULE retained_image) noexcept {
    if (runtime != nullptr) {
      // Retiring a source/output owns no in-flight recording at this point.
      // If the SDK cannot retire, retaining the session is safer than
      // removing its image under an outstanding context.
      for (;;) {
        const auto status = RuntimeDx12::Destroy(&runtime);
        if (status.result == Result::READY) break;
        if (status.result != Result::BUSY) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
      }
    }
    if (retained_image != nullptr) FreeLibrary(retained_image);
  }

 public:
  ~SessionDx12() { Retire(); }

  // May only be requested once by a current device owner. Filesystem work,
  // loader calls and SDK initialization execute on the worker.
  bool Start(const SessionStartupDx12& input) {
    if (input.device == nullptr || (input.game_core == nullptr && !input.owns_device_startup)) return false;
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || started_ || retired_) return false;
    started_ = true;
    startup_progress_.store("official_sr_preparing", std::memory_order_relaxed);
    try {
      std::thread worker([session = shared_from_this(),
                          device = Microsoft::WRL::ComPtr<ID3D12Device>(input.device),
                          core = input.game_core, data = input.application_data, identify = input.identify_device,
                          may_initialize = input.may_initialize, keep_initialized_device = input.keep_initialized_device] {
        RuntimeDx12* opened = nullptr;
        HMODULE retained_core = nullptr;
        Status status{.result = Result::FAILED, .reason = "official_sr_initialization_failed"};
        try {
          auto api = ApiDx12::Sdk();
          if (core != nullptr) {
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                   reinterpret_cast<LPCWSTR>(core), &retained_core) || retained_core != core) {
              api = {};
            } else {
              api = ApiDx12::BorrowedCore(retained_core);
            }
          }
          if (api) {
            const wchar_t* paths[]{data.c_str()};
            const NVSDK_NGX_FeatureCommonInfo info{
                .PathListInfo = {paths, static_cast<unsigned>(std::size(paths))},
                .LoggingInfo = {.LoggingCallback = +[](const char*, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {},
                                .MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_OFF, .DisableOtherLoggingSinks = true}};
            status = RuntimeDx12::Create(api,
                {.device = device.Get(), .application_data = data.c_str(), .feature_info = &info,
                 .ownership = (core == nullptr ? SessionOwnership::INITIALIZE_OWNED_DEVICE
                                               : SessionOwnership::BORROW_INITIALIZED_DEVICE),
                 .identify_device = identify, .may_initialize = may_initialize,
                 .startup_progress = &session->startup_progress_, .keep_initialized_device = keep_initialized_device},
                &opened);
          } else if (core != nullptr) {
            status = {.result = Result::UNSUPPORTED, .reason = "game_sr_session_unavailable"};
          }
        } catch (...) {
          // Keep the original frames and publish the failed startup.
        }
        {
          std::unique_lock ticket(session->mutex_);
          if (!session->retired_) {
            session->runtime_ = std::exchange(opened, nullptr);
            session->retained_game_core_ = std::exchange(retained_core, nullptr);
            session->status_ = status;
            if (status.result == Result::BUSY) session->started_ = false;
          }
        }
        Close(opened, retained_core);
      });
      worker.detach();
      return true;
    } catch (...) {
      started_ = false;
      status_ = {.result = Result::FAILED, .reason = "official_sr_worker_failed"};
      return false;
    }
  }

  bool Started() noexcept {
    std::unique_lock lock(mutex_, std::try_to_lock);
    return !lock.owns_lock() || started_;
  }

  // Keep this shared session until that output's NGX/resources really retire.
  RuntimeDx12* Read(Status* status) noexcept {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock()) return nullptr;
    if (status != nullptr) {
      *status = status_;
      if (started_ && status->result == Result::BUSY) {
        status->reason = startup_progress_.load(std::memory_order_acquire);
      }
    }
    return (!retired_ && status_.result == Result::READY ? runtime_ : nullptr);
  }

  // Call only after all retained output references have been released.
  void Retire() {
    std::unique_lock lock(mutex_);
    if (retired_) return;
    retired_ = true;
    if (runtime_ == nullptr && retained_game_core_ == nullptr) return;
    try {
      std::thread worker([runtime = runtime_, image = retained_game_core_] { Close(runtime, image); });
      runtime_ = nullptr;
      retained_game_core_ = nullptr;
      worker.detach();
    } catch (...) {
      // The closed owner is no longer made visible for any new frame.
    }
  }
};

struct StreamDx12 {
  struct Output {
    std::shared_ptr<SessionDx12> session;
    PresentDx12 edit;
    PreparedFeatureOwnerDx12 preparation;
    BridgeDx11 bridge_dx11;
    ID3D12Device* device = nullptr;  // Compared only; the session owns it.
    bool prepare_needed = true;
    bool unproven_submission = false;

    static void Retire(Output* retired) {
      if (retired->unproven_submission) return;
      try {
        // A swapchain can release while its own last GPU edit is pending.
        // The private context survives until the real queue point completes.
        std::thread worker([retired] {
          for (;;) {
            const auto preparation = retired->preparation.Retire();
            if (preparation.result == Result::BUSY) {
              std::this_thread::sleep_for(std::chrono::milliseconds(4));
              continue;
            }
            if (preparation.result != Result::READY) return;
            const auto status = retired->edit.Destroy();
            if (status.result == Result::READY && retired->bridge_dx11.Destroy()) {
              delete retired;
              return;
            }
            if (status.result != Result::READY && status.result != Result::BUSY) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
          }
        });
        worker.detach();
      } catch (...) {
        // Retain outstanding GPU references if a worker cannot start.
      }
    }
  };

  std::shared_ptr<Output> output;
  Status status{.result = Result::UNSUPPORTED, .reason = "output_has_no_color_access"};
  uint64_t owner_attempt = 0;
  int64_t accepted_ns = 0;
  bool written = false;
  bool accepted = false;
  bool experimental_jitter = false;

  void Retire() {
    owner_attempt = 0;
    written = accepted = false;
    output.reset();
  }
};

}  // namespace renodx::addons::dlss5::native_dlaa
