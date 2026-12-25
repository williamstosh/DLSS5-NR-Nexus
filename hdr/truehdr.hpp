/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <filesystem>
#include <memory>

#include "../sr/video_runtime.hpp"
#include "truehdr_settings.hpp"

namespace renodx::addons::dlss5::hdr::truehdr {

// One owner per presenting queue, kept until the last submission drains.
// Private D3D11 bridge devices have their own session. DX12 and translated
// outputs use the existing per-device lease shared with DLAA, SR and VSR.
class StreamDx12 {
  using Session = native_dlaa::SessionDx12;
  using Feature = sr::video::TrueHdrFeatureDx12;
  using Result = native_dlaa::Result;
  using Status = native_dlaa::Status;

 public:
  StreamDx12() = default;
  StreamDx12(const StreamDx12&) = delete;
  StreamDx12& operator=(const StreamDx12&) = delete;

  Status Prepare(ID3D12Device* device, const std::filesystem::path& addon_directory,
                 const std::shared_ptr<Session>& bridge_session = {}, bool private_interop = false) noexcept {
    if (!device || (device_ && device != device_.Get())
        || (bridge_session && session_ && bridge_session != session_)) {
      return {.result = Result::INVALID_INPUT, .reason = "truehdr_device_changed"};
    }
    if (feature_) return feature_->Read();
    try {
      if (!session_) {
        const auto identity = temporal_backend::client::NATIVE_DEVICE_IDENTITY(device);
        if (!identity) return {.result = Result::INVALID_INPUT, .reason = "truehdr_missing_device_identity"};
        session_ = (bridge_session ? bridge_session : Session::ForDevice(identity));
        if (!session_) return {.result = Result::BUSY, .reason = "truehdr_device_retiring"};
        device_ = device;
      }
      Status status{.result = Result::BUSY, .reason = "truehdr_session_pending"};
      auto* runtime = session_->ReadTrueHdr(&status);
      if (!runtime) {
        if (status.result == Result::BUSY && !session_->Started()) {
          const auto api = (bridge_session ? sr::Api::DX11 : (private_interop ? sr::Api::VULKAN : sr::Api::DX12));
          sr::video::StartSessionDx12(session_.get(), device, addon_directory, api);
        }
        return status;
      }
      if (temporal_backend::client::NATIVE_DEVICE_IDENTITY(device) != runtime->device_identity) {
        return {.result = Result::INVALID_INPUT, .reason = "truehdr_session_mismatch"};
      }
      native_recording_ = runtime->device.Get() != device;
      feature_ = Feature::Start(session_, runtime);
      return feature_->Read();
    } catch (...) {
      return {.reason = "truehdr_worker_failed"};
    }
  }

  // The caller owns the list and restores its descriptor bindings after NGX.
  // Both textures enter and leave in COMMON even when Evaluate fails.
  Status Record(ID3D12GraphicsCommandList* commands, ID3D12Resource* input, ID3D12Resource* output,
                const Settings& settings) noexcept {
    if (!feature_) return {.result = Result::BUSY, .reason = "truehdr_not_prepared"};
    if (native_recording_) {
      renodx::utils::directx::NativeFromReShadeProxy(&commands);
      renodx::utils::directx::NativeFromReShadeProxy(&input);
      renodx::utils::directx::NativeFromReShadeProxy(&output);
    }
    return feature_->Record(commands, input, output, settings);
  }

  sr::RuntimeIdentity Identity() const noexcept {
    return feature_ ? feature_->Identity() : sr::RuntimeIdentity{};
  }

 private:
  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  std::shared_ptr<Session> session_;
  std::shared_ptr<Feature> feature_;
  bool native_recording_ = false;
};

}  // namespace renodx::addons::dlss5::hdr::truehdr
