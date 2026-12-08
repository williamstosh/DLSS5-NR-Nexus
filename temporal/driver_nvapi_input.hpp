// SPDX-FileCopyrightText: Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#include <unknwn.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iterator>
#include <mutex>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct::nvapi {

// Flip metering ABI and interface IDs from the NVIDIA NVAPI headers at
// 51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e. See THIRD_PARTY_NOTICES.md.
enum Status : int32_t {
  OK = 0,
  LIBRARY_NOT_FOUND = -2,
  NO_IMPLEMENTATION = -3,
  INVALID_ARGUMENT = -5,
};

struct FlipConfig {
  uint32_t version;
  uint32_t nFramesPerBatch;
  uint32_t flipConfigFeedbackMask;
  uint32_t nPresentedFramesPerBatch;
  float timePerBatchMs;
  float minControlFrameTimeMs;
};

static_assert(sizeof(FlipConfig) == 24 && alignof(FlipConfig) == 4);
inline constexpr uint32_t FLIP_CONFIG_VERSION = sizeof(FlipConfig) | (2u << 16);
inline constexpr uint32_t FLIP_CONFIG_FEEDBACK_OK = 0;
inline constexpr uint32_t FLIP_CONFIG_FEEDBACK_NO_IFLIP = 1u << 0;
inline constexpr uint32_t MAX_FRAMES_PER_FLIP_BATCH = 8;

class FlipMetering {
 public:
  FlipMetering() noexcept {
    // DXGI may still call the driver dispatch when a retained physical chain
    // is released, after all of its pacing owners are gone. Keep the successful
    // NvAPI initialization and module reference for the life of the process.
    static std::mutex mutex;
    static SetFlipConfigCall process_dispatch = nullptr;
    std::scoped_lock lock(mutex);
    status_ = (process_dispatch != nullptr ? OK : LoadDispatch(process_dispatch));
    set_flip_config_ = process_dispatch;
  }

  FlipMetering(const FlipMetering&) = delete;
  FlipMetering& operator=(const FlipMetering&) = delete;

  Status GetStatus() const noexcept { return status_; }

  Status SetFlipConfig(IUnknown* queue, uint32_t source, FlipConfig* config) const noexcept {
    return set_flip_config_(queue, source, config);
  }

 private:
  using LibraryCall = Status(__cdecl*)();
  using SetFlipConfigCall = Status(__cdecl*)(IUnknown*, uint32_t, FlipConfig*);

  static Status LoadDispatch(SetFlipConfigCall& dispatch) noexcept {
    wchar_t path[MAX_PATH];
    constexpr wchar_t suffix[] = L"\\nvapi64.dll";
    const auto system_length = GetSystemDirectoryW(path, MAX_PATH);
    if (system_length == 0 || system_length > std::size(path) - std::size(suffix)) {
      return LIBRARY_NOT_FOUND;
    }
    // A game can already have a proxy loaded with the same DLL basename.
    std::ranges::copy(suffix, path + system_length);
    const auto library = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (library == nullptr) return LIBRARY_NOT_FOUND;

    using QueryInterface = void*(__cdecl*)(uint32_t);
    const auto query = std::bit_cast<QueryInterface>(GetProcAddress(library, "nvapi_QueryInterface"));
    const auto initialize = (query != nullptr ? reinterpret_cast<LibraryCall>(query(0x0150e828)) : nullptr);
    const auto unload = (query != nullptr ? reinterpret_cast<LibraryCall>(query(0xd22bdd7e)) : nullptr);
    auto status = (initialize != nullptr && unload != nullptr ? initialize() : NO_IMPLEMENTATION);
    if (status == OK) {
      dispatch = reinterpret_cast<SetFlipConfigCall>(query(0xf3148c42));
      if (dispatch != nullptr) return OK;
      [[maybe_unused]] const auto unload_status = unload();
      status = NO_IMPLEMENTATION;
    }
    FreeLibrary(library);
    return status;
  }

  SetFlipConfigCall set_flip_config_ = nullptr;
  Status status_ = NO_IMPLEMENTATION;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct::nvapi
