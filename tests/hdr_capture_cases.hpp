/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "d3d12_test_gpu.hpp"

namespace hdr_capture_cases {
namespace nr = renodx::addons::dlss5;
namespace capture = nr::internal::video_capture;
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;

inline void Run(d3d12_test::Gpu& gpu, const std::filesystem::path& directory) {
  std::filesystem::path resolved;
  if (!nr::screenshot::ResolveCaptureParent(directory, &resolved)) {
    std::cout << "SKIP HDR pair readback: DEV export requires a local project tmp directory on drive D\n";
    return;
  }
  const auto wait_for = [](capture::Kind kind, std::string_view phase) {
    const auto deadline = GetTickCount64() + 5000;
    while (GetTickCount64() < deadline) {
      const auto status = capture::Read(kind);
      if (phase == status.phase) return;
      if (std::string_view(status.phase) == "failed") throw std::runtime_error(status.reason);
      Sleep(1);
    }
    throw std::runtime_error("HDR pair readback timeout");
  };
  // Neither packed nor FP16 rows are aligned to a D3D12 row pitch.
  constexpr UINT width = 17, height = 5;
  const auto upload = [&](DXGI_FORMAT format, const std::vector<uint32_t>& bytes) {
    ComPtr<ID3D12Resource> image;
    Check(SUCCEEDED(nr::temporal_backend::AllocateVideoColor(gpu.device.Get(), {width, height}, format, &image,
                        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)), "HDR fixture texture");
    auto transfer = gpu.CreateTextureTransfer(image.Get());
    gpu.Transition(image.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(image.Get(), transfer, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size() * sizeof(uint32_t),
                      width * nr::screenshot::internal::DiagnosticPixelBytes(format));
    gpu.Transition(image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    return image;
  };
  const auto check_raw = [](const std::filesystem::path& path, const std::vector<uint32_t>& expected) {
    if (std::filesystem::file_size(path) != expected.size() * sizeof(uint32_t)) return false;
    std::vector<uint32_t> actual(expected.size());
    std::ifstream raw(path, std::ios::binary);
    raw.read(reinterpret_cast<char*>(actual.data()), actual.size() * sizeof(uint32_t));
    return raw && actual == expected;
  };
  const std::vector<uint32_t> source(width * height, 0xff0000ffu);
  const auto input = upload(DXGI_FORMAT_R8G8B8A8_UNORM, source);
  for (const auto kind : {capture::Kind::HDR_CAPTURE, capture::Kind::HDR_MEASURE, capture::Kind::VIDEO}) {
    const bool pq = kind == capture::Kind::HDR_CAPTURE;
    const bool linear = kind == capture::Kind::HDR_MEASURE;
    const nr::temporal_backend::HdrTargetDx12 target{
        .format = pq ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT,
        .color_space = pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709};
    const std::vector<uint32_t> result(width * height * (linear ? 2 : 1), pq ? 0xc00003ffu : linear ? 0x3c003c00u : 0xff00ff00u);
    const auto output = upload(kind == capture::Kind::VIDEO ? DXGI_FORMAT_R8G8B8A8_UNORM : target.format, result);
    const nr::temporal_backend::VideoFrameDx12 frame{
        .queue = gpu.queue.Get(), .commands = gpu.list.Get(), .input = input.Get(), .output = output.Get(),
        .buffer_generation = 34, .application_attempt = 53, .slot = 2};
    Check(!capture::Start(resolved, kind), "arm base pair");
    wait_for(kind, "armed");
    if (kind == capture::Kind::VIDEO) {
      capture::Record(&gpu, frame, nr::sr::Api::DX12, {});
    } else {
      capture::Record(&gpu, frame, nr::sr::Api::DX12,
          {.state = nr::hdr::State::ACTIVE, .backend = 1, .output = pq ? 1u : 2u, .peak_nits = 1000,
           .shader_mode = 1, .paper_white_nits = 203, .reason = "mock"}, target);
    }
    Check(std::string_view(capture::Read(kind).phase) == "recorded", "one matching record");
    gpu.Submit();
    capture::Submitted(&gpu, gpu.fence.Get(), gpu.serial);
    capture::Presented(&frame, S_OK);
    capture::Presented(&gpu, DXGI_ERROR_WAS_STILL_DRAWING);
    Check(std::string_view(capture::Read(kind).phase) == "submitted", "another owner or retry cannot complete presentation");
    capture::Presented(&gpu, S_OK);
    wait_for(kind, "saved");
    const auto path = capture::Read(kind).directory;
    const auto meta = nlohmann::json::parse(std::ifstream(path / "metadata.json"));
    Check(meta["gpu_completed"] && meta["present_result"] == 0 && meta["fence_value"] == gpu.serial
              && meta["application_attempt"] == 53 && meta["buffer_generation"] == 34, "completed pair identity");
    if (kind == capture::Kind::VIDEO) {
      Check(meta["schema"] == "nr-nexus-video-pair-v1" && !meta["input"].contains("stats"), "VSR schema unchanged");
    } else {
      Check(meta["schema"] == "nr-nexus-hdr-pair-v1" && meta["output"]["color_space"] == target.color_space
                && meta["output"]["content_color_space"] == target.color_space
                && meta["output"]["content_color_space_source"] == "declared"
                && meta["input"]["content_color_space"] == frame.color_space
                && meta["input"]["content_color_space_source"] == "declared"
                && meta["output"]["format"] == target.format && meta["output"]["stats"]["valid_pixels"] == width * height
                && meta["input"]["stats"]["valid_pixels"] == width * height
                && std::abs(meta["input"]["stats"]["mean_y_nits"].get<float>() - 203.f * .2126f) < .01f
                && std::abs(meta["output"]["stats"]["mean_y_nits"].get<float>() - (pq ? 2627.f : 80.f)) < .01f,
            "base-pair copies preserve the two separate color spaces");
    }
    if (kind == capture::Kind::HDR_MEASURE) {
      Check(!std::filesystem::exists(path / "input.raw") && !std::filesystem::exists(path / "output.raw")
                && !meta["input"].contains("file") && !meta["output"].contains("file"), "summary mode writes metadata only");
    } else {
      Check(check_raw(path / "input.raw", source) && check_raw(path / "output.raw", result), "packed pixels match after copy");
    }
  }
  std::cout << "PASS HDR base pair: D3D12 readback/Fence/worker, model and Present=MOCK, display=unverified\n";
}
}  // namespace hdr_capture_cases
#endif
