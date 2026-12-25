// SPDX-License-Identifier: GPL-3.0-only
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "../../temporal/vfg_portable_protocol.hpp"
#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/pipeline/VfgBackend.h"
#include "veyra/pipeline/VfgAmdDmlBackend.h"
#include "veyra/pipeline/GpuPassUtils.h"

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
namespace protocol = renodx::addons::dlss5::temporal_backend::vfg::portable;
using protocol::Request;
using protocol::Reply;
using protocol::Op;
using Backend = veyra::pipeline::VfgAmdDmlBackend;

namespace {
fs::path models_path, runtime_path, shaders_path;
}

namespace veyra::runtime {
fs::path applicationRoot() { return runtime_path; }
fs::path userDataDirectory() { return runtime_path; }
fs::path shaderDirectory() { return shaders_path; }
std::string pathUtf8(const fs::path& path) {
  const auto utf8 = path.u8string();
  return std::string(utf8.begin(), utf8.end());
}
}
namespace veyra::pipeline {
std::wstring VfgBackend::runtimeDirectory(const std::wstring& root) { return root; }
}

namespace {
struct Failure {
  HRESULT hr;
};
void Check(HRESULT hr) {
  if (FAILED(hr)) throw Failure{hr};
}
void Require(bool condition, HRESULT hr = E_INVALIDARG) {
  if (!condition) throw Failure{hr};
}
struct UniqueHandle {
  HANDLE h = nullptr;
  ~UniqueHandle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
  UniqueHandle() = default;
  explicit UniqueHandle(HANDLE handle) : h(handle) {}
  UniqueHandle(const UniqueHandle&) = delete;
  UniqueHandle& operator=(const UniqueHandle&) = delete;
};

bool Transfer(HANDLE pipe, void* data, DWORD length, bool writing) {
  auto* bytes = static_cast<BYTE*>(data);
  while (length) {
    DWORD transferred = 0;
    const auto ok = writing ? WriteFile(pipe, bytes, length, &transferred, nullptr)
                            : ReadFile(pipe, bytes, length, &transferred, nullptr);
    if (!ok || !transferred) return false;
    bytes += transferred;
    length -= transferred;
  }
  return true;
}

void Barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
             D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
  list->ResourceBarrier(1, &barrier);
}

HANDLE Decode(uint64_t value) { return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value)); }

struct Worker {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Fence> input_fence, output_fence, drain_fence;
  UniqueHandle event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
  std::array<ComPtr<ID3D12CommandAllocator>, 8> allocators;
  ComPtr<ID3D12GraphicsCommandList> list;
  std::array<ComPtr<ID3D12Resource>, 4> inputs;
  std::array<ComPtr<ID3D12Resource>, 14> outputs;
  std::array<ComPtr<ID3D12Resource>, 2> endpoint;
  ComPtr<ID3D12Resource> result, scratch;
  ComPtr<ID3D12RootSignature> swizzle_signature;
  ComPtr<ID3D12PipelineState> swizzle_pipeline;
  ComPtr<ID3D12DescriptorHeap> swizzle_heap;
  Backend backend;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  UINT64 footprint_size = 0;
  uint64_t drain_value = 0, last_input_value = 0, last_output_value = 0;
  unsigned width = 0, height = 0, current = UINT_MAX, parity = 0, multiplier = 0;
  unsigned allocator_index = 0, last_phase = 0;
  bool swap_channels = false, pair_active = false, initialized = false;
  bool history_valid = false;

  void Drain() {
    Check(queue->Signal(drain_fence.Get(), ++drain_value));
    Check(drain_fence->SetEventOnCompletion(drain_value, event.h));
    const auto wait = WaitForSingleObject(event.h, 15000);
    Require(wait == WAIT_OBJECT_0, wait == WAIT_TIMEOUT ? HRESULT_FROM_WIN32(ERROR_TIMEOUT)
                                                        : HRESULT_FROM_WIN32(GetLastError()));
    Check(device->GetDeviceRemovedReason());
    allocator_index = 0;
  }

  void Begin() {
    Require(allocator_index < allocators.size());
    auto& allocator = allocators[allocator_index++];
    Check(allocator->Reset());
    Check(list->Reset(allocator.Get(), nullptr));
  }

  void Execute() {
    Check(list->Close());
    ID3D12CommandList* lists[]{list.Get()};
    queue->ExecuteCommandLists(1, lists);
    Check(device->GetDeviceRemovedReason());
  }

  void Initialize(const Request& request) {
    UniqueHandle input_handle{Decode(request.x)}, output_handle{Decode(request.y)};
    Require(!initialized && event.h && request.a >= 64 && request.b >= 64
            && request.a <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
            && request.b <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
    width = request.a;
    height = request.b;
    auto format = static_cast<DXGI_FORMAT>(request.c);
    switch (format) {
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        swap_channels = true;
        format = DXGI_FORMAT_R8G8B8A8_UNORM;
        break;
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        format = DXGI_FORMAT_R8G8B8A8_UNORM;
        break;
      default:
        break;
    }
    Require(format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R10G10B10A2_UNORM,
            DXGI_ERROR_UNSUPPORTED);
    Require((request.d == 1 || request.d == 2) && (!request.z || protocol::IsFlowTarget(request.d, request.z)));
    ComPtr<IDXGIFactory4> factory;
    Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    const LUID luid{request.e, static_cast<LONG>(request.f)};
    Check(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)));
    DXGI_ADAPTER_DESC1 adapter_description{};
    Check(adapter->GetDesc1(&adapter_description));
    Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    Check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    Check(device->OpenSharedHandle(input_handle.h, IID_PPV_ARGS(&input_fence)));
    Check(device->OpenSharedHandle(output_handle.h, IID_PPV_ARGS(&output_fence)));
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&drain_fence)));
    for (auto& allocator : allocators) {
      Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    }
    Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(),
                                    nullptr, IID_PPV_ARGS(&list)));
    Check(list->Close());

    using veyra::pipeline::makeTexture;
    for (auto& texture : endpoint) {
      texture = makeTexture(device.Get(), width, height, format, swap_channels);
      Require(texture.Get() != nullptr, E_OUTOFMEMORY);
    }
    result = makeTexture(device.Get(), width, height, format, true);
    Require(result.Get() != nullptr, E_OUTOFMEMORY);
    const auto desc = result->GetDesc();
    device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &footprint_size);
    if (swap_channels) {
      scratch = makeTexture(device.Get(), width, height, format, true);
      Require(scratch.Get() != nullptr, E_OUTOFMEMORY);
      // Each GPU pass uses fixed descriptors; none are rewritten while the queue is using them.
      D3D12_DESCRIPTOR_RANGE ranges[2]{{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0},
                                      {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 1}};
      D3D12_ROOT_PARAMETER parameter{};
      parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      parameter.DescriptorTable = {2, ranges};
      D3D12_ROOT_SIGNATURE_DESC root_desc{};
      root_desc.NumParameters = 1;
      root_desc.pParameters = &parameter;
      ComPtr<ID3DBlob> signature;
      Check(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr));
      Check(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                        IID_PPV_ARGS(&swizzle_signature)));
      std::ifstream shader(shaders_path / L"NexusVfgSwizzle.dxil", std::ios::binary);
      const std::vector<char> bytecode{std::istreambuf_iterator<char>(shader), std::istreambuf_iterator<char>()};
      Require(!bytecode.empty(), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
      D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
      pso.pRootSignature = swizzle_signature.Get();
      pso.CS = {bytecode.data(), bytecode.size()};
      Check(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&swizzle_pipeline)));
      D3D12_DESCRIPTOR_HEAP_DESC heap_desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 6,
                                            D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
      Check(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&swizzle_heap)));
      heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
      ComPtr<ID3D12DescriptorHeap> staging;
      Check(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&staging)));
      const auto increment = device->GetDescriptorHandleIncrementSize(heap_desc.Type);
      auto handle = staging->GetCPUDescriptorHandleForHeapStart();
      for (unsigned i = 0; i < 3; ++i) {
        auto* src = i == 2 ? result.Get() : scratch.Get();
        auto* dest = i == 2 ? scratch.Get() : endpoint[i].Get();
        device->CreateShaderResourceView(src, nullptr, handle);
        handle.ptr += increment;
        device->CreateUnorderedAccessView(dest, nullptr, nullptr, handle);
        handle.ptr += increment;
      }
      device->CopyDescriptorsSimple(6, swizzle_heap->GetCPUDescriptorHandleForHeapStart(),
                                      staging->GetCPUDescriptorHandleForHeapStart(), heap_desc.Type);
    }

    veyra::gfx::D3D12DeviceContext context(device.Get(), adapter_description);
    Require(backend.initialize(context, queue.Get(), models_path.wstring(), width, height,
                               format, 8, protocol::FlowTarget(request.d, static_cast<uint32_t>(request.z)), request.d), E_FAIL);
    initialized = true;
  }

  void Register(const Request& request) {
    UniqueHandle handle{Decode(request.x)};
    Require(initialized && (!pair_active || request.op == Op::OUTPUT));
    Require(request.op == Op::INPUT ? request.a < inputs.size() : request.a < outputs.size());
    auto& slot = request.op == Op::INPUT ? inputs[request.a] : outputs[request.a];
    Require(!pair_active || !slot);
    ComPtr<ID3D12Resource> resource;
    Check(device->OpenSharedHandle(handle.h, IID_PPV_ARGS(&resource)));
    const auto desc = resource->GetDesc();
    Require(desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && desc.Width >= footprint_size);
    slot = std::move(resource);
    if (request.op == Op::INPUT && request.a == current) history_valid = false;
  }

  void Swizzle(ID3D12Resource* src, ID3D12Resource* dest, unsigned index) {
    Barrier(list.Get(), src, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Barrier(list.Get(), dest, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[]{swizzle_heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(swizzle_signature.Get());
    list->SetPipelineState(swizzle_pipeline.Get());
    auto descriptor = swizzle_heap->GetGPUDescriptorHandleForHeapStart();
    descriptor.ptr += static_cast<UINT64>(index * 2)
        * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    list->SetComputeRootDescriptorTable(0, descriptor);
    list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    Barrier(list.Get(), src, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    Barrier(list.Get(), dest, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  }

  void Capture(unsigned slot, unsigned index, Backend::CaptureMode mode) {
    auto* staging = swap_channels ? scratch.Get() : endpoint[index].Get();
    D3D12_TEXTURE_COPY_LOCATION source{}, destination{};
    source.pResource = inputs[slot].Get();
    source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    source.PlacedFootprint = footprint;
    destination.pResource = staging;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    // Shared buffers remain COMMON at command-list boundaries (implicit promotion/decay).
    Barrier(list.Get(), staging, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    Barrier(list.Get(), staging, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    if (swap_channels) {
      Swizzle(staging, endpoint[index].Get(), index);
    }
    auto* texture = endpoint[index].Get();
    Barrier(list.Get(), texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Require(backend.capture(list.Get(), texture, index, mode), E_FAIL);
    Barrier(list.Get(), texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  }

  void Pair(const Request& request) {
    Require(initialized && !pair_active && request.a < inputs.size() && request.b < inputs.size()
            && request.a != request.b && inputs[request.a] && inputs[request.b]
            && request.c >= 2 && request.c <= 8 && request.x > last_input_value);
    const bool reuse = request.d != 0 && history_valid && request.a == current;
    Check(queue->Wait(input_fence.Get(), request.x));
    Begin();
    if (reuse) {
      parity = 1u - parity;
    } else {
      backend.reset();
      parity = 1;
      Capture(request.a, 0, Backend::CaptureMode::ResetPair);
    }
    Capture(request.b, parity, Backend::CaptureMode::ComparePair);
    Execute();
    Require(backend.hasPair(), E_FAIL);
    current = request.b;
    last_input_value = request.x;
    multiplier = request.c;
    last_phase = 0;
    pair_active = true;
    history_valid = false;
  }

  void Phase(const Request& request) {
    Require(pair_active && request.a >= 1 && request.a < multiplier && request.a > last_phase
            && request.b < outputs.size() && outputs[request.b] && request.x > last_output_value);
    Require(backend.generate(parity, request.a, multiplier, false), E_FAIL);
    Begin();
    Barrier(list.Get(), result.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Require(backend.copyOutput(list.Get(), result.Get(), parity, false), E_FAIL);
    if (request.a * 2u < multiplier) {
      // The upstream cut branch repeats the current endpoint at every phase.
      // The exact cut time is unknown between real frames; choose the closest
      // endpoint instead of shifting all detected cuts to the first phase.
      // copyOutput leaves the per-parity cut flag in PREDICATION state.
      auto* previous = endpoint[1u - parity].Get();
      auto* cut_flags = backend.shotChangeResults();
      Require(cut_flags != nullptr, E_FAIL);
      Barrier(list.Get(), result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
      Barrier(list.Get(), previous, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      // EQUAL_ZERO skips the copy when the cut flag is zero.
      list->SetPredication(cut_flags, parity * sizeof(uint64_t), D3D12_PREDICATION_OP_EQUAL_ZERO);
      list->CopyResource(result.Get(), previous);
      list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
      Barrier(list.Get(), previous, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      Barrier(list.Get(), result.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    } else {
      Barrier(list.Get(), result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    }
    auto* source_texture = result.Get();
    if (swap_channels) {
      Swizzle(result.Get(), scratch.Get(), 2);
      source_texture = scratch.Get();
    }
    D3D12_TEXTURE_COPY_LOCATION source{}, destination{};
    source.pResource = source_texture;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    destination.pResource = outputs[request.b].Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = footprint;
    Barrier(list.Get(), source_texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    Barrier(list.Get(), source_texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    Execute();
    Check(queue->Signal(output_fence.Get(), request.x));
    last_phase = request.a;
    last_output_value = request.x;
  }

  void EndPair() {
    Require(pair_active);
    Drain();
    pair_active = false;
    history_valid = true;
  }

  void Close() {
    if (queue && drain_fence && (pair_active || initialized)) {
      Drain();
      backend.shutdown();
    }
  }
};
}

int wmain(int argc, wchar_t** argv) try {
  Require(argc == 13);
  HANDLE read_pipe = nullptr, write_pipe = nullptr, ack_event = nullptr;
  for (int i = 1; i < argc; i += 2) {
    const std::wstring name = argv[i];
    if (name == L"--read") read_pipe = Decode(std::stoull(argv[i + 1], nullptr, 16));
    else if (name == L"--write") write_pipe = Decode(std::stoull(argv[i + 1], nullptr, 16));
    else if (name == L"--ack") ack_event = Decode(std::stoull(argv[i + 1], nullptr, 16));
    else if (name == L"--models") models_path = fs::path(argv[i + 1]);
    else if (name == L"--runtime") runtime_path = fs::path(argv[i + 1]);
    else if (name == L"--shaders") shaders_path = fs::path(argv[i + 1]);
    else Require(false);
  }
  Require(read_pipe && write_pipe && ack_event && models_path.is_absolute() && runtime_path.is_absolute()
          && shaders_path.is_absolute());
  UniqueHandle input{read_pipe}, output{write_pipe}, ack{ack_event};
  Require(fs::is_regular_file(models_path / L"nvVFXVideoFrameGeneration.dll")
          && fs::is_regular_file(runtime_path / L"DirectML.dll")
          && fs::is_regular_file(runtime_path / L"onnxruntime.dll"));
  Require(SetEnvironmentVariableW(L"VEYRA_VFG_DML_RUNTIME", runtime_path.c_str()) != FALSE);
  SetEnvironmentVariableW(L"VEYRA_AMD_VFG_RUNTIME", nullptr);
  // The protocol is authoritative, not the upstream test harness's override.
  SetEnvironmentVariableW(L"VEYRA_TEST_AMD_VFG_FLOW_RES", nullptr);
  Require(SetEnvironmentVariableW(L"VEYRA_VFG_RUNTIME", models_path.c_str()) != FALSE);

  Worker worker;
  Request request;
  while (Transfer(input.h, &request, sizeof(request), false)) {
    Reply reply{protocol::MAGIC, protocol::VERSION, request.sequence, S_OK};
    try {
      Require(request.magic == protocol::MAGIC && request.version == protocol::VERSION);
      switch (request.op) {
        case Op::INIT: worker.Initialize(request); break;
        case Op::INPUT:
        case Op::OUTPUT: worker.Register(request); break;
        case Op::PAIR: worker.Pair(request); break;
        case Op::PHASE: worker.Phase(request); break;
        case Op::END_PAIR: worker.EndPair(); break;
        case Op::CLOSE: worker.Close(); break;
        default: Require(false); break;
      }
    } catch (const Failure& failure) {
      reply.status = failure.hr;
    } catch (const std::exception& error) {
      std::fprintf(stderr, "%s\n", error.what());
      reply.status = E_FAIL;
    }
    if (!Transfer(output.h, &reply, sizeof(reply), true) || !SetEvent(ack.h) || FAILED(reply.status)
        || request.op == Op::CLOSE) {
      return FAILED(reply.status) ? 2 : 0;
    }
  }
  worker.Close();
  return 0;
} catch (...) {
  return 2;
}

