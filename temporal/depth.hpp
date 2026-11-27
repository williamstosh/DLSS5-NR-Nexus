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
#include <wrl/client.h>

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include "../brand.h"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

struct DepthSession {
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
  std::string error;

  ~DepthSession() {
    if (api != nullptr) {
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

  // Session initialization runs on the anchor worker, never on a frame's
  // rendering thread. The supplied queue belongs to the same native device.
  bool Initialize(ID3D12Device* device, ID3D12CommandQueue* command_queue, const std::filesystem::path& assets) {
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
        || !Check(api->DisableTelemetryEvents(environment))) return false;
    OrtSessionOptions* options = nullptr;
    if (!Check(api->CreateSessionOptions(&options))) return false;
    const auto release_options = [this](OrtSessionOptions* value) { api->ReleaseSessionOptions(value); };
    const std::unique_ptr<OrtSessionOptions, decltype(release_options)> option_owner(options, release_options);
    if (!Check(api->DisableMemPattern(options))
        || !Check(api->SetSessionExecutionMode(options, ORT_SEQUENTIAL))
        || !Check(api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL))
        || !Check(dml_api->SessionOptionsAppendExecutionProvider_DML1(options, dml_device.Get(), queue.Get()))
        || !Check(api->CreateSession(environment, (assets / L"depth-anything-v2-small.onnx").c_str(), options, &session))
        || !Check(api->CreateMemoryInfo("DML", OrtDeviceAllocator, 0, OrtMemTypeDefault, &memory))) return false;
    OrtTypeInfo* type = nullptr;
    if (!Check(api->SessionGetInputTypeInfo(session, 0, &type))) return false;
    const auto release_type = [this](OrtTypeInfo* value) { api->ReleaseTypeInfo(value); };
    const std::unique_ptr<OrtTypeInfo, decltype(release_type)> type_owner(type, release_type);
    const OrtTensorTypeAndShapeInfo* shape = nullptr;
    size_t dimensions = 0;
    std::array<int64_t, 4> input_shape{};
    if (!Check(api->CastTypeInfoToTensorInfo(type, &shape)) || !Check(api->GetDimensionsCount(shape, &dimensions))) return false;
    if (dimensions != input_shape.size() || !Check(api->GetDimensions(shape, input_shape.data(), input_shape.size()))
        || input_shape[0] != 1 || input_shape[1] != 3 || input_shape[2] <= 0 || input_shape[3] <= 0
        || input_shape[2] > 4096 || input_shape[3] > 4096) {
      error = "Depth model input is not a fixed RGB anchor graph";
      return false;
    }
    height = static_cast<uint32_t>(input_shape[2]);
    width = static_cast<uint32_t>(input_shape[3]);
    return true;
  }

  // GPU-backed OrtValues retain their allocation wrappers until the provider's
  // work is finished. Only this worker invokes the session; there is no CPU
  // image/tensor round-trip in this interface.
  bool Run(ID3D12Resource* input, ID3D12Resource* output) {
    if (session == nullptr || input == nullptr || output == nullptr) return false;
    void* input_allocation = nullptr;
    void* output_allocation = nullptr;
    OrtValue* input_value = nullptr;
    OrtValue* output_value = nullptr;
    OrtIoBinding* binding = nullptr;
    const auto release = [&](int*) {
      if (binding != nullptr) api->ReleaseIoBinding(binding);
      if (output_value != nullptr) api->ReleaseValue(output_value);
      if (input_value != nullptr) api->ReleaseValue(input_value);
      if (output_allocation != nullptr) Check(dml_api->FreeGPUAllocation(output_allocation));
      if (input_allocation != nullptr) Check(dml_api->FreeGPUAllocation(input_allocation));
    };
    int release_key = 0;
    const std::unique_ptr<int, decltype(release)> cleanup(&release_key, release);
    const std::array<int64_t, 4> input_shape{1, 3, height, width};
    const std::array<int64_t, 3> output_shape{1, height, width};
    if (!Check(dml_api->CreateGPUAllocationFromD3DResource(input, &input_allocation))
        || !Check(dml_api->CreateGPUAllocationFromD3DResource(output, &output_allocation))
        || !Check(api->CreateTensorWithDataAsOrtValue(memory, input_allocation, input->GetDesc().Width,
                                                      input_shape.data(), input_shape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input_value))
        || !Check(api->CreateTensorWithDataAsOrtValue(memory, output_allocation, output->GetDesc().Width,
                                                      output_shape.data(), output_shape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &output_value))
        || !Check(api->CreateIoBinding(session, &binding))
        || !Check(api->BindInput(binding, "image", input_value))
        || !Check(api->BindOutput(binding, "inverse_depth", output_value))
        || !Check(api->RunWithBinding(session, nullptr, binding))) return false;
    return true;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
