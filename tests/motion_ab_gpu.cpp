/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include <fcntl.h>
#include <io.h>

#include <array>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string_view>
#include <vector>

#include "d3d12_test_gpu.hpp"
#include "../temporal_backend_api.hpp"

namespace backend = renodx::addons::dlss5::temporal_backend;
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;

// motion_ab.py streams one endpoint at a time. No frame files or runtime copies are needed.
int wmain(int count, wchar_t** arguments) {
  try {
    Check(count == 4, "expected companion, shader directory and estimator");
    const std::wstring_view estimator(arguments[3]);
    const bool nvof = estimator == L"nvof";
    Check(nvof || estimator == L"amd", "unsupported estimator");
    Check(_setmode(_fileno(stdin), _O_BINARY) != -1 && _setmode(_fileno(stdout), _O_BINARY) != -1, "binary pipes");
    std::wcout.rdbuf(std::wcerr.rdbuf());
    std::array<uint32_t, 5> header{};
    Check(std::fread(header.data(), sizeof(header), 1, stdin) == 1, "missing stream header");
    const auto [width, height, dxgi, depth, vendor] = header;
    Check(width >= 64 && height >= 64 && width <= 8192 && height <= 8192 && depth <= 1
              && (dxgi == DXGI_FORMAT_R8G8B8A8_UNORM || dxgi == DXGI_FORMAT_R16G16B16A16_FLOAT
                  || dxgi == DXGI_FORMAT_R10G10B10A2_UNORM),
          "unsupported stream layout");
    const auto shader = [&](const wchar_t* name) {
      std::ifstream file(std::filesystem::path(arguments[2]) / name, std::ios::binary);
      std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
      Check(!bytes.empty(), "production shader missing");
      return bytes;
    };
    const auto guides = shader(L"temporal_guides.cso");
    const auto flow = (nvof ? shader(L"temporal_nvof.cso") : std::vector<uint8_t>{});
    const auto module = LoadLibraryExW(arguments[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    Check(module != nullptr, "temporal companion unavailable");
    const auto create = reinterpret_cast<backend::CreateDx12Fn>(GetProcAddress(module, "NexusTemporalCreateDx12"));
    const auto record = reinterpret_cast<backend::RecordWithMotionSourceDx12Fn>(
        GetProcAddress(module, "NexusTemporalRecordWithMotionSourceDx12"));
    const auto stage = reinterpret_cast<backend::StageNvofTunedDx12Fn>(GetProcAddress(module, "NexusTemporalStageNvofTunedDx12"));
    const auto commit = reinterpret_cast<backend::CommitDx12Fn>(GetProcAddress(module, "NexusTemporalCommitDx12"));
    const auto destroy = reinterpret_cast<backend::DestroyDx12Fn>(GetProcAddress(module, "NexusTemporalDestroyDx12"));
    Check(create && record && commit && destroy && (!nvof || stage), "temporal ABI missing");
    d3d12_test::Gpu gpu(true, width, height, &D3D12CreateDevice, D3D12_COMMAND_LIST_TYPE_DIRECT, vendor);
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    LARGE_INTEGER driver{};
    Check(SUCCEEDED(gpu.factory->EnumAdapterByLuid(gpu.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)))
              && SUCCEEDED(adapter->GetDesc(&desc))
              && SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)), "adapter identity");
    const auto analysis = backend::AmdAnalysisExtent(width, height);
    const auto format = static_cast<DXGI_FORMAT>(dxgi);
    const backend::CreateDx12 info{
        .device = gpu.device.Get(), .width = width, .height = height,
        .analysis_width = analysis.width, .analysis_height = analysis.height,
        .format = format, .guides_shader = {.data = guides.data(), .size = guides.size()},
        .estimate_depth = false, .normalize_native_depth = depth != 0};
    void* owner = nullptr;
    Check(create(&info, &owner) == backend::Result::READY && owner, "create temporal context");
    std::unique_ptr<void, backend::DestroyDx12Fn> context(owner, destroy);
    const auto color = gpu.Texture(width, height, format, D3D12_RESOURCE_STATE_COPY_DEST);
    auto color_transfer = gpu.CreateTextureTransfer(color.Get());
    ComPtr<ID3D12Resource> surface;
    d3d12_test::TextureTransfer depth_transfer, vectors, confidence;
    if (depth != 0) {
      surface = gpu.Texture(width, height, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
      depth_transfer = gpu.CreateTextureTransfer(surface.Get());
    }
    std::vector<uint8_t> pixels;
    const auto upload = [&](ID3D12Resource* texture, d3d12_test::TextureTransfer* transfer) {
      pixels.resize(transfer->row_bytes * transfer->rows);
      Check(std::fread(pixels.data(), 1, pixels.size(), stdin) == pixels.size(), "truncated plane");
      gpu.UploadTexture(texture, *transfer, pixels.data(), pixels.size(), transfer->row_bytes);
    };
    constexpr auto sampled = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const auto download = [&](ID3D12Resource* texture, DXGI_FORMAT expected, d3d12_test::TextureTransfer* transfer) {
      Check(texture != nullptr && texture->GetDesc().Format == expected
                && texture->GetDesc().Width == width && texture->GetDesc().Height == height, "guide format or size");
      if (!transfer->readback) {
        *transfer = gpu.CreateTextureTransfer(texture);
      }
      gpu.Transition(texture, sampled, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(texture, *transfer);
      gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, sampled);
    };
    for (uint32_t sequence = 1; ; ++sequence) {
      uint32_t reset = 0;
      Check(std::fread(&reset, sizeof(reset), 1, stdin) == 1, "missing stream terminator");
      if (reset == UINT32_MAX) break;
      Check(reset <= 1 && (sequence > 1 || reset != 0), "invalid reset");
      upload(color.Get(), &color_transfer);
      if (surface) {
        upload(surface.Get(), &depth_transfer);
        gpu.Transition(surface.Get(), D3D12_RESOURCE_STATE_COPY_DEST, sampled);
      }
      const backend::FrameDx12 input{
          .commands = gpu.list.Get(), .color = color.Get(), .color_state = D3D12_RESOURCE_STATE_COPY_DEST,
          .color_space = (dxgi == DXGI_FORMAT_R10G10B10A2_UNORM ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                          : dxgi == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                   : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709),
          .source_generation = 1, .source_sequence = sequence, .slot = (sequence - 1) % backend::RING_SIZE,
          .reset = reset != 0, .native_depth = surface.Get(), .want_estimated_depth = false};
      backend::NvofSettingsReceiptDx12 settings{.input = analysis};
      if (nvof) {
        gpu.Submit();
        const backend::StageNvofDx12 request{
            .source = &input, .queue = gpu.queue.Get(), .source_fence = gpu.fence.Get(), .source_value = gpu.serial,
            .shader = {.data = flow.data(), .size = flow.size()}};
        const backend::NvofTuningDx12 tuning{};
        backend::NvofOutcomeDx12 outcome;
        const auto staged = stage(owner, &request, &tuning, &outcome, &settings);
        Check(staged == backend::Result::READY || staged == backend::Result::WARMING,
              outcome.reason != nullptr ? outcome.reason : "NVOF unavailable");
      }
      backend::OutputDx12 output;
      backend::MotionSourceDx12 origin{};
      const auto result = record(owner, &input, &output, &origin);
      Check((result == backend::Result::READY || result == backend::Result::WARMING)
                && output.motion_ready == (result == backend::Result::READY)
                && output.depth_ready == (depth != 0)
                && output.source_generation == 1 && output.source_sequence == sequence, "guide recording or identity");
      if (output.motion_ready) {
        Check(origin == (nvof ? backend::MotionSourceDx12::NV_ESTIMATED : backend::MotionSourceDx12::AMD_ESTIMATED),
              "unexpected estimator fallback");
        download(output.motion, DXGI_FORMAT_R16G16_FLOAT, &vectors);
        download(output.confidence, DXGI_FORMAT_R16_FLOAT, &confidence);
      }
      if (surface) {
        gpu.Transition(surface.Get(), sampled, D3D12_RESOURCE_STATE_COPY_DEST);
      }
      gpu.Submit();
      Check(gpu.fence->GetCompletedValue() == gpu.serial, "GPU completion");
      const backend::SubmittedDx12 submission{.fence = gpu.fence.Get(), .value = gpu.serial,
          .source_generation = 1, .source_sequence = sequence, .slot = input.slot};
      commit(owner, &submission);
      const std::array<uint32_t, 9> receipt{
          sequence, output.motion_ready, desc.VendorId, desc.DeviceId, driver.LowPart,
          static_cast<uint32_t>(driver.HighPart), settings.input.width, settings.input.height, settings.initialized_grid};
      Check(std::fwrite(receipt.data(), sizeof(receipt), 1, stdout) == 1, "receipt write");
      if (output.motion_ready) {
        for (const auto* plane : {&vectors, &confidence}) {
          const auto bytes = gpu.ReadTexture(*plane);
          Check(std::fwrite(bytes.data(), 1, bytes.size(), stdout) == bytes.size(), "guide write");
        }
      }
      Check(std::fflush(stdout) == 0, "flush receipt");
    }
    return 0;
  } catch (const std::exception& e) {
    std::wcerr << L"motion A/B: " << e.what() << L'\n';
    return 1;
  }
}
