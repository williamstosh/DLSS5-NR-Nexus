/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg {

// Motion, then depth. Consumers take the copies in COMMON and restore COMMON
// before releasing the lease after the final GPU read.
struct EarlyGuides {
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> originals, images;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;
  uint64_t source_epoch = 0;
  uint64_t source_sequence = 0;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg
