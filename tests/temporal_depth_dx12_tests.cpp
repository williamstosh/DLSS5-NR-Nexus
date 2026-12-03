/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include "../temporal/depth.hpp"

#include <dxgi1_6.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string_view>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace backend = renodx::addons::dlss5::temporal_backend;

int wmain(int count, wchar_t** arguments) {
  if (count != 4) return 2;
  const auto require = [](bool valid, const char* message) {
    if (!valid) {
      std::cerr << message << '\n';
      throw message;
    }
  };
  try {
    ComPtr<IDXGIFactory6> factory;
    require(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))), "DXGI creation failed");
    ComPtr<IDXGIAdapter1> adapter;
    require(SUCCEEDED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))), "GPU unavailable");
    ComPtr<ID3D12Device> device;
    require(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))), "D3D12 creation failed");
    ComPtr<ID3D12CommandQueue> queue;
    const D3D12_COMMAND_QUEUE_DESC queue_desc{};
    require(SUCCEEDED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))), "Queue creation failed");
    backend::dx12::DepthSession session;
    const auto initialized_at = std::chrono::steady_clock::now();
    const bool initialized = session.Initialize(device.Get(), queue.Get(), arguments[1]);
    if (std::wstring_view(arguments[2]) == L"--expect-init-failure") {
      const auto expected_error = std::filesystem::path(arguments[3]).string();
      require(!expected_error.empty() && !initialized && session.session == nullptr
                  && session.error.find(expected_error) != std::string::npos,
              "Unexpected DA2 initialization result or failure reason");
      std::cout << "DML_DEPTH_REJECTED " << session.error << '\n';
      return 0;
    }
    if (!initialized) {
      std::cerr << session.error << '\n';
      return 1;
    }
    std::cout << "DML model initialized graph=" << session.graph_name
              << " width=" << session.width << " height=" << session.height
              << " cpu_ms=" << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - initialized_at).count() << '\n';
    const auto read = [&](const wchar_t* path) {
      std::ifstream stream(std::filesystem::path(path), std::ios::binary);
      return std::vector<uint8_t>((std::istreambuf_iterator<char>(stream)), {});
    };
    const auto input_bytes = read(arguments[2]);
    const auto reference_bytes = read(arguments[3]);
    const uint64_t elements = uint64_t{session.width} * session.height;
    require(input_bytes.size() == elements * 3 * sizeof(float) && reference_bytes.size() == elements * sizeof(float), "Tensor reference shape mismatch");
    const auto buffer = [&](uint64_t bytes, D3D12_HEAP_TYPE heap_type, D3D12_RESOURCE_STATES state) {
      const D3D12_HEAP_PROPERTIES heap{.Type = heap_type};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, .Flags = (heap_type == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE)};
      ComPtr<ID3D12Resource> resource;
      require(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&resource))), "Tensor buffer creation failed");
      return resource;
    };
    auto input = buffer(input_bytes.size(), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto output = buffer(reference_bytes.size(), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto upload = buffer(input_bytes.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto readback = buffer(reference_bytes.size(), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    void* data = nullptr;
    const D3D12_RANGE empty{0, 0};
    require(SUCCEEDED(upload->Map(0, &empty, &data)), "Tensor upload mapping failed");
    std::memcpy(data, input_bytes.data(), input_bytes.size());
    upload->Unmap(0, nullptr);
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    require(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))), "Allocator unavailable");
    require(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))), "Command list unavailable");
    list->CopyResource(input.Get(), upload.Get());
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                   .Transition = {.pResource = input.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_COPY_DEST, .StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS}};
    list->ResourceBarrier(1, &barrier);
    list->Close();
    ID3D12CommandList* commands[]{list.Get()};
    queue->ExecuteCommandLists(1, commands);
    const auto dispatched_at = std::chrono::steady_clock::now();
    if (!session.Run(input.Get(), output.Get())) {
      std::cerr << session.error << '\n';
      return 1;
    }
    std::cout << "DML GPU-backed Run cpu_ms=" << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - dispatched_at).count() << '\n';
    // DirectML submitted on the exact producer queue. The later copy sees its
    // actual GPU tensor; the production interface never maps it on the CPU.
    require(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "Readback recording reset failed");
    barrier.Transition = {.pResource = output.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
    list->CopyResource(readback.Get(), output.Get());
    list->Close();
    queue->ExecuteCommandLists(1, commands);
    ComPtr<ID3D12Fence> fence;
    require(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "Completion fence unavailable");
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    require(event != nullptr && SUCCEEDED(queue->Signal(fence.Get(), 1)) && SUCCEEDED(fence->SetEventOnCompletion(1, event)), "Completion registration failed");
    require(WaitForSingleObject(event, 30'000) == WAIT_OBJECT_0 && fence->GetCompletedValue() != UINT64_MAX, "Depth GPU completion failed");
    CloseHandle(event);
    require(SUCCEEDED(readback->Map(0, nullptr, &data)), "Actual depth mapping failed");
    const auto* actual = static_cast<const float*>(data);
    const auto* reference = reinterpret_cast<const float*>(reference_bytes.data());
    double error_sum = 0.;
    double maximum_error = 0.;
    for (uint64_t index = 0; index < elements; ++index) {
      require(std::isfinite(actual[index]), "Non-finite actual GPU depth");
      const auto difference = std::abs(static_cast<double>(actual[index]) - reference[index]);
      error_sum += difference;
      maximum_error = std::max(maximum_error, difference);
    }
    readback->Unmap(0, nullptr);
    const auto mean_error = error_sum / elements;
    std::cout << "DML_DEPTH_NATIVE mae=" << mean_error << " max=" << maximum_error << " floats=" << elements << '\n';
    require(mean_error < 0.02 && maximum_error < 0.15, "DML anchor differs from official-model CPU reference");
    std::cout << "PASS official Small depth DirectML native GPU I/O; production propagation and NR/FG delivery not tested\n";
    return 0;
  } catch (...) {
    return 1;
  }
}
