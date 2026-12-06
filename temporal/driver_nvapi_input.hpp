// SPDX-FileCopyrightText: Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#include <unknwn.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iterator>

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
inline constexpr uint32_t MAX_FRAMES_PER_FLIP_BATCH = 8;

class FlipMetering {
 public:
  FlipMetering() noexcept {
    wchar_t path[MAX_PATH];
    constexpr wchar_t suffix[] = L"\\nvapi64.dll";
    const auto system_length = GetSystemDirectoryW(path, MAX_PATH);
    if (system_length == 0 || system_length > std::size(path) - std::size(suffix)) {
      status_ = LIBRARY_NOT_FOUND;
      return;
    }
    // A game can already have a proxy loaded with the same DLL basename.
    std::ranges::copy(suffix, path + system_length);
    library_ = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (library_ == nullptr) {
      status_ = LIBRARY_NOT_FOUND;
      return;
    }

    using QueryInterface = void*(__cdecl*)(uint32_t);
    const auto query = std::bit_cast<QueryInterface>(GetProcAddress(library_, "nvapi_QueryInterface"));
    if (query == nullptr) return;

    const auto initialize = reinterpret_cast<LibraryCall>(query(0x0150e828));
    const auto unload = reinterpret_cast<LibraryCall>(query(0xd22bdd7e));
    if (initialize == nullptr || unload == nullptr) return;

    status_ = initialize();
    if (status_ != OK) return;
    unload_ = unload;
    set_flip_config_ = reinterpret_cast<SetFlipConfigCall>(query(0xf3148c42));
    if (set_flip_config_ == nullptr) {
      status_ = NO_IMPLEMENTATION;
    }
  }

  FlipMetering(const FlipMetering&) = delete;
  FlipMetering& operator=(const FlipMetering&) = delete;

  ~FlipMetering() {
    if (unload_ != nullptr) {
      [[maybe_unused]] const auto status = unload_();
    }
    if (library_ != nullptr) {
      FreeLibrary(library_);
    }
  }

  Status GetStatus() const noexcept { return status_; }

  Status SetFlipConfig(IUnknown* queue, uint32_t source, FlipConfig* config) const noexcept {
    return set_flip_config_(queue, source, config);
  }

 private:
  using LibraryCall = Status(__cdecl*)();
  using SetFlipConfigCall = Status(__cdecl*)(IUnknown*, uint32_t, FlipConfig*);

  HMODULE library_ = nullptr;
  LibraryCall unload_ = nullptr;
  SetFlipConfigCall set_flip_config_ = nullptr;
  Status status_ = NO_IMPLEMENTATION;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct::nvapi
