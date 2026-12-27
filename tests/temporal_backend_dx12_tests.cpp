/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#include "../temporal_backend_api.hpp"

using Microsoft::WRL::ComPtr;
namespace backend = renodx::addons::dlss5::temporal_backend;

int wmain(int count, wchar_t** arguments) {
  if (count != 3) return 2;
  const auto require = [](bool valid, const char* message) {
    if (!valid) {
      std::cerr << message << '\n';
      throw message;
    }
  };
  try {
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    ComPtr<IDXGIFactory6> factory;
    require(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))), "DXGI factory unavailable");
    ComPtr<IDXGIAdapter1> adapter;
    require(SUCCEEDED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))), "Native GPU unavailable");
    DXGI_ADAPTER_DESC1 adapter_desc{};
    adapter->GetDesc1(&adapter_desc);
    std::wcout << L"Adapter=" << adapter_desc.Description << L" debug=" << (debug != nullptr) << L'\n';
    ComPtr<ID3D12Device> device;
    require(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))), "D3D12 device unavailable");
    ComPtr<ID3D12InfoQueue> messages;
    device.As(&messages);
    ComPtr<ID3D12CommandQueue> queue;
    const D3D12_COMMAND_QUEUE_DESC queue_desc{};
    require(SUCCEEDED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))), "Queue creation failed");
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    require(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))), "Allocator creation failed");
    require(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))), "List creation failed");
    list->Close();
    ComPtr<ID3D12Fence> fence;
    require(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "Fence creation failed");
    HANDLE completed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    require(completed != nullptr, "Fence event unavailable");
    uint64_t signal = 0;
    const auto submit = [&] {
      require(SUCCEEDED(list->Close()), "Command list close failed");
      ID3D12CommandList* commands[]{list.Get()};
      queue->ExecuteCommandLists(1, commands);
      require(SUCCEEDED(queue->Signal(fence.Get(), ++signal)), "GPU fence signal failed");
      require(SUCCEEDED(fence->SetEventOnCompletion(signal, completed)), "GPU event registration failed");
      require(WaitForSingleObject(completed, 30'000) == WAIT_OBJECT_0 && fence->GetCompletedValue() != UINT64_MAX, "Native GPU work did not complete");
    };
    std::ifstream shader_file(std::filesystem::path(arguments[2]), std::ios::binary);
    const std::vector<uint8_t> shader((std::istreambuf_iterator<char>(shader_file)), {});
    require(!shader.empty(), "Compiled production shader missing");
    HMODULE module = LoadLibraryExW(arguments[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    require(module != nullptr, "Actual temporal module failed to load");
    const auto create = reinterpret_cast<backend::CreateDx12Fn>(GetProcAddress(module, "NexusTemporalCreateDx12"));
    const auto record = reinterpret_cast<backend::RecordDx12Fn>(GetProcAddress(module, "NexusTemporalRecordDx12"));
    const auto commit = reinterpret_cast<backend::CommitDx12Fn>(GetProcAddress(module, "NexusTemporalCommitDx12"));
    const auto destroy = reinterpret_cast<backend::DestroyDx12Fn>(GetProcAddress(module, "NexusTemporalDestroyDx12"));
    require(create && record && commit && destroy, "Temporal module API missing");
    constexpr uint32_t width = 256, height = 128;
    void* context = nullptr;
    const backend::CreateDx12 create_info{.device = device.Get(), .width = width, .height = height, .analysis_width = width, .analysis_height = height, .format = DXGI_FORMAT_R8G8B8A8_UNORM, .guides_shader = {.data = shader.data(), .size = shader.size()}};
    require(create(&create_info, &context) == backend::Result::READY && context, "Actual AMD context creation failed");
    const D3D12_HEAP_PROPERTIES gpu_heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC color_desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0}};
    ComPtr<ID3D12Resource> color;
    require(SUCCEEDED(device->CreateCommittedResource(&gpu_heap, D3D12_HEAP_FLAG_NONE, &color_desc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&color))),
            "Source texture creation failed");
    const D3D12_HEAP_PROPERTIES upload_heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
    const D3D12_RESOURCE_DESC upload_desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = uint64_t{width} * height * 4, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    ComPtr<ID3D12Resource> upload;
    require(SUCCEEDED(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &upload_desc,
                                                      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload))),
            "Source upload creation failed");
    uint8_t* input_pixels = nullptr;
    const D3D12_RANGE empty_read{0, 0};
    require(SUCCEEDED(upload->Map(0, &empty_read, reinterpret_cast<void**>(&input_pixels))), "Source upload mapping failed");
    backend::OutputDx12 output;
    for (uint32_t frame = 0; frame < 16u; ++frame) {
      for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
          const uint32_t source_x = (x + width - (frame * 8) % width) % width;
          const uint32_t pattern = ((source_x / 4) * 73856093u) ^ ((y / 4) * 19349663u);
          const auto value = static_cast<uint8_t>(32 + pattern % 192);
          const auto index = (y * width + x) * 4;
          input_pixels[index] = input_pixels[index + 1] = input_pixels[index + 2] = value;
          input_pixels[index + 3] = 255;
        }
      }
      require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "Source recording reset failed");
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = {.Footprint = {.Format = DXGI_FORMAT_R8G8B8A8_UNORM, .Width = width, .Height = height, .Depth = 1, .RowPitch = width * 4}}};
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
      const backend::FrameDx12 input{.commands = list.Get(), .color = color.Get(), .color_state = D3D12_RESOURCE_STATE_COPY_DEST, .source_generation = 1, .source_sequence = frame + 1, .slot = frame % backend::RING_SIZE, .reset = frame == 0};
      const auto result = record(context, &input, &output);
      require(result == backend::Result::READY || result == backend::Result::WARMING, "Actual AMD dispatch failed");
      require(output.dispatched_sources == frame + 1 && output.motion_ready == (frame >= 6), "AMD warmup or source count wrong");
      submit();
      const backend::SubmittedDx12 submission{.fence = fence.Get(), .value = signal, .source_generation = input.source_generation, .source_sequence = input.source_sequence, .slot = input.slot};
      commit(context, &submission);
    }
    require(output.depth_ready && output.depth != nullptr, "Missing native depth must produce a fixed plane");
    upload->Unmap(0, nullptr);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    uint64_t readback_size = 0;
    const auto motion_desc = output.motion->GetDesc();
    device->GetCopyableFootprints(&motion_desc, 0, 1, 0, &footprint, nullptr, nullptr, &readback_size);
    const D3D12_HEAP_PROPERTIES read_heap{.Type = D3D12_HEAP_TYPE_READBACK};
    auto read_desc = upload_desc;
    read_desc.Width = readback_size;
    ComPtr<ID3D12Resource> readback;
    require(SUCCEEDED(device->CreateCommittedResource(&read_heap, D3D12_HEAP_FLAG_NONE, &read_desc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))),
            "Motion readback creation failed");
    require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "Motion recording reset failed");
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                   .Transition = {.pResource = output.motion, .Subresource = 0, .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
    list->ResourceBarrier(1, &barrier);
    const D3D12_TEXTURE_COPY_LOCATION source{.pResource = output.motion, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(1, &barrier);
    submit();
    uint8_t* pixels = nullptr;
    require(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&pixels))), "Motion readback mapping failed");
    const auto half = [](uint16_t bits) {
      const auto exponent = (bits >> 10) & 31;
      const auto mantissa = bits & 1023;
      const float magnitude = (exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
                                             : std::ldexp(1.f + static_cast<float>(mantissa) / 1024.f, static_cast<int>(exponent) - 15));
      return (bits & 0x8000 ? -magnitude : magnitude);
    };
    std::vector<float> x_vectors;
    for (uint32_t y = 24; y < height - 24; y += 8) {
      const auto* row = reinterpret_cast<const uint16_t*>(pixels + y * footprint.Footprint.RowPitch);
      for (uint32_t x = 48; x < width - 48; x += 8) x_vectors.push_back(half(row[x * 2]) * width);
    }
    readback->Unmap(0, nullptr);
    std::sort(x_vectors.begin(), x_vectors.end());
    const auto median = x_vectors[x_vectors.size() / 2];
    std::cout << "AMD_OF_NATIVE median_dx=" << median << " expected=-8 source_frames=" << output.dispatched_sources << '\n';
    require(median < -5.f && median > -11.f, "Actual AMD flow direction/scale incorrect");
    // The plane uses FP16 0.5 over the full visible region. Reuse the larger motion readback allocation.
    const auto depth_desc = output.depth->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT depth_footprint{};
    uint64_t depth_readback_size = 0;
    device->GetCopyableFootprints(&depth_desc, 0, 1, 0, &depth_footprint, nullptr, nullptr, &depth_readback_size);
    require(depth_desc.Format == DXGI_FORMAT_R16_FLOAT && depth_readback_size <= readback_size, "Unexpected plane format");
    require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "Plane recording reset failed");
    barrier.Transition = {.pResource = output.depth, .Subresource = 0, .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                          .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
    const D3D12_TEXTURE_COPY_LOCATION plane_source{.pResource = output.depth, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const D3D12_TEXTURE_COPY_LOCATION plane_dest{.pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                               .PlacedFootprint = depth_footprint};
    list->CopyTextureRegion(&plane_dest, 0, 0, 0, &plane_source, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(1, &barrier);
    submit();
    require(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&pixels))), "Plane readback mapping failed");
    for (uint32_t y = 0; y < height; ++y) {
      const auto* row = reinterpret_cast<const uint16_t*>(pixels + y * depth_footprint.Footprint.RowPitch);
      require(std::all_of(row, row + width, [](uint16_t value) { return value == 0x3800u; }), "Missing depth is not a 0.5 plane");
    }
    readback->Unmap(0, &empty_read);
    std::cout << "FIXED_PLANE_NATIVE full_coverage=" << width * height << " fp16=0.5\n";
    // The body readback samples the confirmed aperture without dispatching
    // OF, advancing the source sequence, or counting surrounding bars.
    constexpr uint32_t left = 32, top = 24, right = width - 32, bottom = height - 24;
    require(SUCCEEDED(upload->Map(0, &empty_read, reinterpret_cast<void**>(&input_pixels))), "Video aperture upload map failed");
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const int value = (x >= left && x < right && y >= top && y < bottom ? 192 : 4);
        const auto pixel = (y * width + x) * 4;
        input_pixels[pixel] = input_pixels[pixel + 1] = input_pixels[pixel + 2] = static_cast<uint8_t>(value);
        input_pixels[pixel + 3] = 255;
      }
    }
    upload->Unmap(0, nullptr);
    void* body_context = nullptr;
    auto body_info = create_info;
    body_info.estimate_depth = false;
    body_info.body_only = true;
    require(create(&body_info, &body_context) == backend::Result::READY, "Body-only context creation failed");
    require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "Body recording reset failed");
    const D3D12_TEXTURE_COPY_LOCATION body_upload{.pResource = upload.Get(),
                                                  .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                                  .PlacedFootprint = {.Footprint = {.Format = DXGI_FORMAT_R8G8B8A8_UNORM, .Width = width, .Height = height, .Depth = 1, .RowPitch = width * 4}}};
    const D3D12_TEXTURE_COPY_LOCATION body_target{.pResource = color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    list->CopyTextureRegion(&body_target, 0, 0, 0, &body_upload, nullptr);
    const backend::FrameDx12 body_input{.commands = list.Get(), .color = color.Get(), .color_state = D3D12_RESOURCE_STATE_COPY_DEST, .visible_x = left, .visible_y = top, .visible_width = right - left, .visible_height = bottom - top, .media_body = {.resource = reinterpret_cast<uintptr_t>(color.Get()), .sample = 19, .observed_ns = 1234}};
    backend::OutputDx12 body_output;
    require(record(body_context, &body_input, &body_output) == backend::Result::READY
                && body_output.body_readback != nullptr && body_output.media_body.sample == 19
                && body_output.motion == nullptr && body_output.dispatched_sources == 0,
            "Body capture incorrectly advanced flow");
    submit();
    void* body_values = nullptr;
    const D3D12_RANGE body_read{0, 64 * sizeof(float)};
    require(SUCCEEDED(body_output.body_readback->Map(0, &body_read, &body_values)), "Body capture could not be read after fence");
    const auto* luma = static_cast<const float*>(body_values);
    const auto [lo, hi] = std::minmax_element(luma, luma + 64);
    require(*lo > .74f && *hi < .76f, "Visible body readback includes bars or wrong color");
    std::cout << "MEDIA_BODY_NATIVE values=64 min=" << *lo << " max=" << *hi << " sample=19 sequence=0\n";
    body_output.body_readback->Unmap(0, &empty_read);
    destroy(body_context);
    auto native_desc = color_desc;
    native_desc.Format = DXGI_FORMAT_R16G16_FLOAT;
    ComPtr<ID3D12Resource> native_motion;
    require(SUCCEEDED(device->CreateCommittedResource(&gpu_heap, D3D12_HEAP_FLAG_NONE, &native_desc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&native_motion))),
            "Jittered native motion creation failed");
    require(SUCCEEDED(upload->Map(0, &empty_read, reinterpret_cast<void**>(&input_pixels))), "Native motion upload map failed");
    for (uint32_t pixel = 0; pixel < width * height; ++pixel) {
      // -0.5/256 in binary16, a static sample with half-pixel jitter.
      auto* pair = reinterpret_cast<uint16_t*>(input_pixels) + pixel * 2;
      pair[0] = 0x9800u;
      pair[1] = 0;
    }
    upload->Unmap(0, nullptr);
    for (uint64_t seq = 1; seq <= 2; ++seq) {
      require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "Jitter test recording reset failed");
      if (seq == 1) {
        const D3D12_TEXTURE_COPY_LOCATION src{.pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = {.Footprint = {.Format = native_desc.Format, .Width = width, .Height = height, .Depth = 1, .RowPitch = width * 4}}};
        const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = native_motion.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        const D3D12_RESOURCE_BARRIER ready{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                           .Transition = {.pResource = native_motion.Get(), .Subresource = 0, .StateBefore = D3D12_RESOURCE_STATE_COPY_DEST, .StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}};
        list->ResourceBarrier(1, &ready);
      }
      const backend::FrameDx12 jittered{.commands = list.Get(), .color = color.Get(), .color_state = D3D12_RESOURCE_STATE_COPY_DEST, .source_generation = 2, .source_sequence = seq, .slot = static_cast<uint32_t>(seq - 1), .native_motion = native_motion.Get(), .want_estimated_depth = false, .motion_includes_jitter = true, .native_jitter_known = true, .native_jitter_u = (seq == 2 ? 0.5f / width : 0.f)};
      const auto recorded = record(context, &jittered, &output);
      require(recorded == (seq == 2 ? backend::Result::READY : backend::Result::WARMING)
                  && output.motion_ready == (seq == 2),
              "Jittered field should wait for the previous offset");
      if (seq == 2) {
        barrier.Transition.pResource = output.motion;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
        const D3D12_TEXTURE_COPY_LOCATION corrected{.pResource = output.motion, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        list->CopyTextureRegion(&destination, 0, 0, 0, &corrected, nullptr);
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list->ResourceBarrier(1, &barrier);
      }
      submit();
    }
    require(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&pixels))), "Normalized jitter readback map failed");
    for (uint32_t row = 0; row < height; ++row) {
      const auto* pairs = reinterpret_cast<const uint16_t*>(pixels + row * footprint.Footprint.RowPitch);
      for (uint32_t column = 0; column < width; ++column) {
        require(half(pairs[column * 2]) == 0.f && half(pairs[column * 2 + 1]) == 0.f,
                "Native motion retained the jitter of the static source");
      }
    }
    readback->Unmap(0, &empty_read);
    std::cout << "NATIVE_JITTER normalization=0px source_delta=0.5px\n";
    unsigned errors = 0;
    if (messages) {
      for (UINT64 index = 0; index < messages->GetNumStoredMessagesAllowedByRetrievalFilter(); ++index) {
        SIZE_T size = 0;
        messages->GetMessage(index, nullptr, &size);
        std::vector<uint8_t> bytes(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
        messages->GetMessage(index, message, &size);
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
          ++errors;
          std::cerr << "D3D12_ERROR " << message->pDescription << '\n';
        }
      }
    }
    destroy(context);
    CloseHandle(completed);
    FreeLibrary(module);
    require(errors == 0, "Actual GPU validation errors");
    std::cout << "PASS AMD optical flow native GPU production backend direction scale warmup; NR/FG/window delivery not tested\n";
    return 0;
  } catch (...) {
    return 1;
  }
}