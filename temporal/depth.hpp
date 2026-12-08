/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>
#include <DirectML.h>
#include <dml_provider_factory.h>
#include <onnxruntime_c_api.h>
#include <windows.h>
#include <bcrypt.h>
#include <wrl/client.h>

#include <array>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include "../brand.h"
#include "depth_graph_shape.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

struct DepthSession {
  static constexpr wchar_t PACKED_ATTENTION_GRAPH[] = L"depth-anything-v2-small-nexus.onnx";
  static constexpr wchar_t LEGACY_PACKED_ATTENTION_GRAPH[] = L"depth-anything-v2-small-xefg.onnx";
  // SHA-256 of the packed graph pinned by host/temporal-lock.json.
  static constexpr std::array<UCHAR, 32> PACKED_ATTENTION_SHA256{
      0xdf, 0x5c, 0xcd, 0x64, 0x1d, 0x24, 0x67, 0xf5, 0x7e, 0x78, 0x89, 0x95, 0x8a, 0xf6, 0x3a, 0x34,
      0x7a, 0x78, 0x61, 0xab, 0xb5, 0x71, 0x05, 0xa3, 0x98, 0x97, 0x50, 0xb8, 0xf6, 0xc4, 0x53, 0xf0};
  static constexpr char INPUT_NAME[] = "image";
  static constexpr char OUTPUT_NAME[] = "inverse_depth";

  // A binding owns the OrtValues and the DML allocations that retain both
  // tensor buffers. Destroy it before its session and after its last queue use.
  struct Binding {
    Binding() = default;
    Binding(const Binding&) = delete;
    Binding& operator=(const Binding&) = delete;
    ~Binding() { Reset(); }

   private:
    friend struct DepthSession;

    void Reset() {
      if (owner == nullptr) return;
      const auto* ort = owner->api;
      if (io != nullptr) {
        ort->ReleaseIoBinding(io);
      }
      const auto release_tensor = [&](OrtValue* value, void* allocation) {
        if (value != nullptr) {
          ort->ReleaseValue(value);
        }
        if (allocation != nullptr) {
          if (auto* status = owner->dml_api->FreeGPUAllocation(allocation); status != nullptr) {
            ort->ReleaseStatus(status);
          }
        }
      };
      release_tensor(output_value, output_allocation);
      release_tensor(input_value, input_allocation);
      owner = nullptr;
      io = nullptr;
      input_value = output_value = nullptr;
      input_allocation = output_allocation = nullptr;
    }

    const DepthSession* owner = nullptr;
    OrtIoBinding* io = nullptr;
    OrtValue* input_value = nullptr;
    OrtValue* output_value = nullptr;
    void* input_allocation = nullptr;
    void* output_allocation = nullptr;
  };

  DepthSession() = default;
  DepthSession(const DepthSession&) = delete;
  DepthSession& operator=(const DepthSession&) = delete;

  HMODULE ort_module = nullptr;
  HMODULE dml_module = nullptr;
  const OrtApi* api = nullptr;
  const OrtDmlApi* dml_api = nullptr;
  OrtEnv* environment = nullptr;
  OrtSession* session = nullptr;
  OrtMemoryInfo* memory = nullptr;
  Microsoft::WRL::ComPtr<IDMLDevice> dml_device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  uint32_t width = 0, height = 0;
  std::string graph_name;
  std::string error;

  ~DepthSession() {
    if (api != nullptr) {
      if (queued_options_ != nullptr) {
        api->ReleaseRunOptions(queued_options_);
      }
      if (memory != nullptr) api->ReleaseMemoryInfo(memory);
      if (session != nullptr) api->ReleaseSession(session);
      if (environment != nullptr) api->ReleaseEnv(environment);
    }
    dml_device.Reset();
    queue.Reset();
    if (ort_module != nullptr) FreeLibrary(ort_module);
    if (dml_module != nullptr) FreeLibrary(dml_module);
  }

  bool Check(OrtStatus* status) {
    if (status == nullptr) return true;
    error = api->GetErrorMessage(status);
    api->ReleaseStatus(status);
    return false;
  }

  // Initialize on a worker, before using the session on the frame path.
  // DirectML uses the supplied queue on the same native device.
  bool Initialize(ID3D12Device* device, ID3D12CommandQueue* command_queue,
                  const std::filesystem::path& assets, bool gpu_only = false,
                  DepthModelInput model_input = DepthModelInput::ORIGINAL) {
    const auto profile = static_cast<uint32_t>(model_input);
    if (!ValidDepthModelInput(profile)) {
      error = "Invalid DA2 input resolution";
      return false;
    }
    const auto [model_width, model_height] = DEPTH_MODEL_EXTENTS[profile];
    const bool specialize = model_input != DepthModelInput::ORIGINAL;
    auto graph_path = assets / PACKED_ATTENTION_GRAPH;
    if (GetFileAttributesW(graph_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
      const auto attribute_error = GetLastError();
      if (attribute_error == ERROR_FILE_NOT_FOUND || attribute_error == ERROR_PATH_NOT_FOUND) {
        graph_path = assets / LEGACY_PACKED_ATTENTION_GRAPH;
      }
    }
    const auto file = CreateFileW(graph_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      error = "Cannot open " + graph_path.filename().string();
      return false;
    }
    const std::unique_ptr<void, decltype(&CloseHandle)> file_owner(file, &CloseHandle);
    LARGE_INTEGER file_size{};
    if (!GetFileSizeEx(file, &file_size) || file_size.QuadPart <= 0
        || file_size.QuadPart > std::numeric_limits<ULONG>::max()) {
      error = "Invalid size for " + graph_path.filename().string();
      return false;
    }
    // Higher profiles specialize a private view after checking the locked
    // graph. The packaged file and the baseline mapping remain read-only.
    const std::unique_ptr<void, decltype(&CloseHandle)> mapping(
        CreateFileMappingW(file, nullptr, specialize ? PAGE_WRITECOPY : PAGE_READONLY, 0, 0, nullptr), &CloseHandle);
    const std::unique_ptr<void, decltype(&UnmapViewOfFile)> graph_bytes(
        (mapping ? MapViewOfFile(mapping.get(), specialize ? FILE_MAP_COPY : FILE_MAP_READ, 0, 0, 0) : nullptr),
        &UnmapViewOfFile);
    const auto graph_size = static_cast<ULONG>(file_size.QuadPart);
    std::array<UCHAR, PACKED_ATTENTION_SHA256.size()> digest{};
    if (graph_bytes == nullptr
        || BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, static_cast<PUCHAR>(graph_bytes.get()), graph_size,
                      digest.data(), static_cast<ULONG>(digest.size())) < 0) {
      error = "Cannot read or hash " + graph_path.filename().string();
      return false;
    }
    if (digest != PACKED_ATTENTION_SHA256) {
      error = "Packed attention SHA-256 mismatch for " + graph_path.filename().string();
      return false;
    }
    if (specialize && !depth_graph_shape::SpecializeVerifiedGraph(
                          {static_cast<uint8_t*>(graph_bytes.get()), graph_size}, {model_width, model_height})) {
      error = "Cannot specialize the packed depth graph";
      return false;
    }

    queue = command_queue;
    dml_module = LoadLibraryExW((assets / L"DirectML.dll").c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    ort_module = LoadLibraryExW((assets / L"onnxruntime.dll").c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (ort_module == nullptr || dml_module == nullptr) {
      error = "Packaged DirectML/ONNX Runtime unavailable";
      return false;
    }
    const auto create_dml = reinterpret_cast<decltype(&DMLCreateDevice)>(GetProcAddress(dml_module, "DMLCreateDevice"));
    const auto get_api = reinterpret_cast<decltype(&OrtGetApiBase)>(GetProcAddress(ort_module, "OrtGetApiBase"));
    if (create_dml == nullptr || get_api == nullptr || FAILED(create_dml(device, DML_CREATE_DEVICE_FLAG_NONE, IID_PPV_ARGS(&dml_device)))) {
      error = "DirectML device creation failed";
      return false;
    }
    api = get_api()->GetApi(ORT_API_VERSION);
    if (api == nullptr) {
      error = "ONNX Runtime API version mismatch";
      return false;
    }
    if (!Check(api->GetExecutionProviderApi("DML", ORT_API_VERSION, reinterpret_cast<const void**>(&dml_api)))
        || !Check(api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, NR_NEXUS_NAME " depth", &environment))
        || !Check(api->DisableTelemetryEvents(environment))
        || !Check(api->CreateMemoryInfo("DML", OrtDeviceAllocator, 0, OrtMemTypeDefault, &memory))) return false;
    if (gpu_only && (!Check(api->CreateRunOptions(&queued_options_))
                     || !Check(api->AddRunConfigEntry(queued_options_, "disable_synchronize_execution_providers", "1")))) return false;

    {
      OrtSessionOptions* options = nullptr;
      if (!Check(api->CreateSessionOptions(&options))) return false;
      const auto release_options = [this](OrtSessionOptions* value) { api->ReleaseSessionOptions(value); };
      const std::unique_ptr<OrtSessionOptions, decltype(release_options)> option_owner(options, release_options);
      OrtSession* candidate = nullptr;
      if (!Check(api->DisableMemPattern(options))
          || !Check(api->SetSessionExecutionMode(options, ORT_SEQUENTIAL))
          || !Check(api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL))
          || !Check(api->AddSessionConfigEntry(options, "session.disable_cpu_ep_fallback", "1"))
          || !Check(dml_api->SessionOptionsAppendExecutionProvider_DML1(options, dml_device.Get(), queue.Get()))
          || !Check(api->CreateSessionFromArray(environment, graph_bytes.get(), graph_size, options, &candidate))) return false;
      const auto release_session = [this](OrtSession* value) { api->ReleaseSession(value); };
      std::unique_ptr<OrtSession, decltype(release_session)> session_owner(candidate, release_session);

      OrtAllocator* allocator = nullptr;
      if (!Check(api->GetAllocatorWithDefaultOptions(&allocator))) return false;
      const auto check_tensor = [&](auto get_count, auto get_name, auto get_type, std::string_view name,
                                    const auto& expected_shape) {
        size_t count = 0;
        if (!Check(get_count(candidate, &count))) return false;
        if (count != 1) return false;
        char* tensor_name = nullptr;
        if (!Check(get_name(candidate, 0, allocator, &tensor_name))) return false;
        const auto release_name = [allocator](char* value) { allocator->Free(allocator, value); };
        const std::unique_ptr<char, decltype(release_name)> name_owner(tensor_name, release_name);
        if (tensor_name == nullptr || name != tensor_name) return false;
        OrtTypeInfo* type = nullptr;
        if (!Check(get_type(candidate, 0, &type))) return false;
        const auto release_type = [this](OrtTypeInfo* value) { api->ReleaseTypeInfo(value); };
        const std::unique_ptr<OrtTypeInfo, decltype(release_type)> type_owner(type, release_type);
        const OrtTensorTypeAndShapeInfo* shape = nullptr;
        ONNXTensorElementDataType element_type{};
        size_t dimensions = 0;
        auto actual_shape = expected_shape;
        return Check(api->CastTypeInfoToTensorInfo(type, &shape)) && shape != nullptr
               && Check(api->GetTensorElementType(shape, &element_type)) && element_type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
               && Check(api->GetDimensionsCount(shape, &dimensions)) && dimensions == actual_shape.size()
               && Check(api->GetDimensions(shape, actual_shape.data(), actual_shape.size())) && actual_shape == expected_shape;
      };
      if (!check_tensor(api->SessionGetInputCount, api->SessionGetInputName, api->SessionGetInputTypeInfo,
                        INPUT_NAME, std::array<int64_t, 4>{1, 3, model_height, model_width})
          || !check_tensor(api->SessionGetOutputCount, api->SessionGetOutputName, api->SessionGetOutputTypeInfo,
                           OUTPUT_NAME, std::array<int64_t, 3>{1, model_height, model_width})) {
        if (error.empty()) {
          error = "Depth graph does not expose matching FP32 image and inverse_depth tensors for "
                  + std::to_string(model_width) + 'x' + std::to_string(model_height);
        }
        return false;
      }
      session = session_owner.release();
    }
    graph_name = graph_path.filename().string();
    height = model_height;
    width = model_width;
    return true;
  }

  void ReportSelection(std::string_view purpose) const {
    std::string message = "[" NR_NEXUS_NAME "] DA2 ";
    message += purpose;
    if (session != nullptr) {
      message += " selected packed attention (" + graph_name + ", input "
                 + std::to_string(width) + 'x' + std::to_string(height) + ')';
    } else {
      message += " unavailable; " + error;
    }
    message += '\n';
    OutputDebugStringA(message.c_str());
  }

  // Bind once per slot. Both resources are distinct GPU UAV buffers of this device.
  bool Bind(ID3D12Resource* input, ID3D12Resource* output, Binding* binding) {
    if (width == 0 || height == 0 || binding == nullptr || binding->owner != nullptr
        || input == nullptr || output == nullptr || input == output) {
      error = "Depth binding requires an initialized session, an empty binding and distinct tensor buffers";
      return false;
    }
    const auto input_description = input->GetDesc();
    const auto output_description = output->GetDesc();
    if (input_description.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER
        || output_description.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER
        || (input_description.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0
        || (output_description.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) {
      error = "Depth tensors require GPU UAV buffers";
      return false;
    }
    const std::array<int64_t, 4> input_shape{1, 3, height, width};
    const std::array<int64_t, 3> output_shape{1, height, width};
    binding->owner = this;
    if (!Check(dml_api->CreateGPUAllocationFromD3DResource(input, &binding->input_allocation))
        || !Check(dml_api->CreateGPUAllocationFromD3DResource(output, &binding->output_allocation))
        || !Check(api->CreateTensorWithDataAsOrtValue(memory, binding->input_allocation, input_description.Width,
                                                      input_shape.data(), input_shape.size(),
                                                      ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &binding->input_value))
        || !Check(api->CreateTensorWithDataAsOrtValue(memory, binding->output_allocation, output_description.Width,
                                                      output_shape.data(), output_shape.size(),
                                                      ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &binding->output_value))
        || !Check(api->CreateIoBinding(session, &binding->io))
        || !Check(api->BindInput(binding->io, INPUT_NAME, binding->input_value))
        || !Check(api->BindOutput(binding->io, OUTPUT_NAME, binding->output_value))) {
      binding->Reset();
      return false;
    }
    return true;
  }

  // The anchor worker uses default run options and its existing completion fence.
  // The caller retains its binding until that fence completes even on failure.
  bool Run(Binding& binding) {
    if (binding.owner != this || binding.io == nullptr) {
      error = "Depth inference requires a binding for this session";
      return false;
    }
    return Check(api->RunWithBinding(session, nullptr, binding.io));
  }

  bool Run(ID3D12Resource* input, ID3D12Resource* output) {
    Binding binding;
    return Bind(input, output, &binding) && Run(binding);
  }

  // Serialize calls to this session. Submit the input write and UAV ordering
  // before RunQueued and the output consumer and retirement fence after it,
  // all on the supplied queue. Both tensors are in UAV state during inference.
  // Keep the session and binding alive through retirement even on run failure,
  // as DirectML can have submitted part of the graph.
  bool RunQueued(Binding& binding) {
    if (queued_options_ == nullptr || binding.owner != this || binding.io == nullptr) {
      error = "Queued depth requires a binding for this GPU-only session";
      return false;
    }
    return Check(api->RunWithBinding(session, queued_options_, binding.io));
  }

 private:
  OrtRunOptions* queued_options_ = nullptr;
};

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
