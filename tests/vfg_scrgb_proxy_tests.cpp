/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../temporal/vfg_scrgb_codec_dx12.hpp"

#include <dxgi1_6.h>
#include <utils/directx.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string_view>

using Microsoft::WRL::ComPtr;
using renodx::addons::dlss5::temporal_backend::vfg::ScRgbCodec;
using renodx::utils::directx::NativeIdentity;

void Check(bool result, const char* message) {
  if (!result) throw std::runtime_error(message);
}

int wmain(int argc, wchar_t** argv) {
  try {
    Check(argc == 2, "explicit project-owned full ReShade host");
    SetEnvironmentVariableW(L"RESHADE_DISABLE_LOADING_CHECK", L"1");
    SetEnvironmentVariableW(L"RESHADE_DISABLE_INPUT_HOOK", L"1");
    SetEnvironmentVariableW(L"RESHADE_DISABLE_NETWORK_HOOK", L"1");
    SetEnvironmentVariableW(L"RESHADE_DISABLE_GRAPHICS_HOOK", nullptr);
    Check(LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) != nullptr, "system D3D12");
    const auto host = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    Check(host != nullptr, "full ReShade DLL loaded");
    const auto create = reinterpret_cast<decltype(&D3D12CreateDevice)>(GetProcAddress(host, "D3D12CreateDevice"));
    Check(create != nullptr, "ReShade device export");

    ComPtr<IDXGIFactory4> factory;
    Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI factory");
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; ; ++i) {
      ComPtr<IDXGIAdapter1> candidate;
      if (factory->EnumAdapters1(i, &candidate) == DXGI_ERROR_NOT_FOUND) break;
      DXGI_ADAPTER_DESC1 desc{};
      if (SUCCEEDED(candidate->GetDesc1(&desc)) && desc.VendorId == 0x10DE && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
        adapter = candidate;
        break;
      }
    }
    Check(adapter != nullptr, "NVIDIA physical adapter");
    ComPtr<ID3D12Device> proxy, native;
    Check(SUCCEEDED(create(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&proxy)))
              && SUCCEEDED(proxy->QueryInterface(__uuidof(renodx::utils::directx::ReShadeRetrieveBaseInterface), &native))
              && proxy.Get() != native.Get() && NativeIdentity(proxy.Get()) == NativeIdentity(native.Get()),
          "actual distinct ReShade/native faces of the same physical D3D12 device");
    constexpr UINT WIDTH = 8, HEIGHT = 8;
    const D3D12_HEAP_PROPERTIES default_heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const D3D12_RESOURCE_DESC source_desc{
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = WIDTH, .Height = HEIGHT, .DepthOrArraySize = 1,
        .MipLevels = 1, .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0},
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS};
    ComPtr<ID3D12Resource> source;
    Check(SUCCEEDED(native->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &source_desc,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&source))), "native FP16 complete B snapshot");
    ComPtr<ID3D12Device> source_owner;
    Check(SUCCEEDED(source->GetDevice(IID_PPV_ARGS(&source_owner))) && source_owner.Get() == native.Get(),
          "snapshot returns native owner instead of the recording proxy");

    D3D12_RESOURCE_DESC packed_desc = source_desc;
    packed_desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
    packed_desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT packed_footprint{}, source_footprint{};
    uint64_t packed_bytes = 0, source_bytes = 0;
    native->GetCopyableFootprints(&packed_desc, 0, 1, 0, &packed_footprint, nullptr, nullptr, &packed_bytes);
    native->GetCopyableFootprints(&source_desc, 0, 1, 0, &source_footprint, nullptr, nullptr, &source_bytes);
    const auto allocate_buffer = [&](ID3D12Device* device, uint64_t bytes, D3D12_HEAP_TYPE type,
                                     D3D12_RESOURCE_STATES state, ID3D12Resource** result) {
      const D3D12_HEAP_PROPERTIES heap{.Type = type, .CreationNodeMask = 1, .VisibleNodeMask = 1};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1,
          .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      Check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state,
                                                        nullptr, IID_PPV_ARGS(result))), "buffer");
    };
    ComPtr<ID3D12Resource> packed, upload, readback;
    allocate_buffer(proxy.Get(), packed_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, &packed);
    allocate_buffer(native.Get(), source_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, &upload);
    allocate_buffer(native.Get(), packed_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, &readback);
    uint8_t* mapped = nullptr;
    Check(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "upload map");
    for (UINT y = 0; y < HEIGHT; ++y) {
      auto* row = reinterpret_cast<uint16_t*>(mapped + source_footprint.Footprint.RowPitch * y);
      for (UINT x = 0; x < WIDTH * 4; ++x) row[x] = 0x3c00;
    }
    upload->Unmap(0, nullptr);

    const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    ComPtr<ID3D12Fence> fence;
    Check(SUCCEEDED(proxy->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)))
              && SUCCEEDED(proxy->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
              && SUCCEEDED(proxy->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                                      IID_PPV_ARGS(&commands)))
              && SUCCEEDED(proxy->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "real proxy recording");
    ComPtr<ID3D12Device> recording_owner;
    Check(SUCCEEDED(commands->GetDevice(IID_PPV_ARGS(&recording_owner))) && recording_owner.Get() == proxy.Get(),
          "recording list reports actual ReShade proxy owner");
    const auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = resource, .Subresource = 0, .StateBefore = before, .StateAfter = after}};
      commands->ResourceBarrier(1, &barrier);
    };
    const D3D12_TEXTURE_COPY_LOCATION upload_location{.pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                                       .PlacedFootprint = source_footprint};
    const D3D12_TEXTURE_COPY_LOCATION source_location{.pResource = source.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                                       .SubresourceIndex = 0};
    transition(source.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    commands->CopyTextureRegion(&source_location, 0, 0, 0, &upload_location, nullptr);
    transition(source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);

    ScRgbCodec canonical;
    ScRgbCodec::Binding rejected, accepted;
    ComPtr<IUnknown> prior_codec_identity, prior_source_identity;
    const auto old_codec_hr = native->QueryInterface(IID_PPV_ARGS(&prior_codec_identity));
    const auto old_source_hr = source->GetDevice(IID_PPV_ARGS(&prior_source_identity));
    std::printf("old codec QI=0x%08lx old source GetDevice(IUnknown)=0x%08lx codec=%p source=%p proxy=%p native=%p\n",
                static_cast<unsigned long>(old_codec_hr), static_cast<unsigned long>(old_source_hr),
                prior_codec_identity.Get(), prior_source_identity.Get(), proxy.Get(), native.Get());
    Check(SUCCEEDED(old_codec_hr) && (FAILED(old_source_hr) || prior_source_identity.Get() != prior_codec_identity.Get()),
          "reproduces old mixed-face IUnknown rejection, with matching source dimensions and transfer");
    const char* stage = nullptr;

    Check(SUCCEEDED(canonical.Initialize(proxy.Get(), WIDTH, HEIGHT, +[](IUnknown* device) noexcept -> const void* {
      return NativeIdentity(device);
    })), "canonical codec initialized with production identity callback");
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> other;
    ComPtr<ID3D12Resource> foreign;
    Check(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
              && SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&other)))
              && NativeIdentity(other.Get()) != NativeIdentity(native.Get())
              && SUCCEEDED(other->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &source_desc,
                           D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&foreign))), "independent WARP device");
    stage = nullptr;
    Check(canonical.RecordPack(commands.Get(), foreign.Get(), D3D12_RESOURCE_STATE_COMMON, packed.Get(),
                              packed_footprint, &rejected, true, &stage) == E_INVALIDARG
              && stage != nullptr && std::string_view(stage) == "codec_texture_device",
          "different native physical device remains rejected");

    Check(SUCCEEDED(canonical.RecordPack(commands.Get(), source.Get(), D3D12_RESOURCE_STATE_COMMON, packed.Get(),
                packed_footprint, &accepted, true)), "same native owner via different COM faces records real VFG scRGB packing");
    transition(packed.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands->CopyBufferRegion(readback.Get(), 0, packed.Get(), 0, packed_bytes);
    transition(packed.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    Check(SUCCEEDED(commands->Close()), "recording closed");
    ID3D12CommandList* lists[]{commands.Get()};
    queue->ExecuteCommandLists(1, lists);
    Check(SUCCEEDED(queue->Signal(fence.Get(), 1)) && accepted.CommitSubmitted(fence.Get(), 1), "actual pack submitted");
    const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Check(event != nullptr && SUCCEEDED(fence->SetEventOnCompletion(1, event))
              && WaitForSingleObject(event, 15000) == WAIT_OBJECT_0, "actual pack GPU fence completed");
    CloseHandle(event);
    Check(accepted.RetireCompleted(), "codec descriptors and texture reads retired");
    const D3D12_RANGE read_range{0, static_cast<SIZE_T>(packed_bytes)};
    Check(SUCCEEDED(readback->Map(0, &read_range, reinterpret_cast<void**>(&mapped))), "packed PQ readback");
    const auto x = std::pow(80.f / 10000.f, .1593017578125f);
    const auto pq = std::pow((.8359375f + 18.8515625f * x) / (1.f + 18.6875f * x), 78.84375f);
    const auto expected = static_cast<int>(std::lround(pq * 1023.f));
    for (UINT y = 0; y < HEIGHT; ++y) {
      const auto* row = reinterpret_cast<const uint32_t*>(mapped + y * packed_footprint.Footprint.RowPitch);
      for (UINT i = 0; i < WIDTH; ++i) {
        for (int shift = 0; shift <= 20; shift += 10) {
          Check(std::abs(static_cast<int>((row[i] >> shift) & 1023u) - expected) <= 2,
                "readback agrees with the original scRGB-to-PQ transform");
        }
        Check((row[i] >> 30) == 3, "opaque alpha");
      }
    }
    const D3D12_RANGE no_write{0, 0};
    readback->Unmap(0, &no_write);
    std::printf("PASS actual ReShade/native mixed-owner rejection reproduced; canonical same-owner pack and %u pixels verified; foreign device rejected. PQ=%d\n",
                WIDTH * HEIGHT, expected);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
  }
}
