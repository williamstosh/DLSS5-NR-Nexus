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
  static constexpr wchar_t ORIGINAL_GRAPH[] = L"depth-anything-v2-small.onnx";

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
                  const wchar_t* graph = ORIGINAL_GRAPH) {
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
        || (gpu_only && !Check(api->AddSessionConfigEntry(options, "session.disable_cpu_ep_fallback", "1")))
        || !Check(dml_api->SessionOptionsAppendExecutionProvider_DML1(options, dml_device.Get(), queue.Get()))
        || !Check(api->CreateSession(environment, (assets / graph).c_str(), options, &session))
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
    if (gpu_only && (!Check(api->CreateRunOptions(&queued_options_))
                     || !Check(api->AddRunConfigEntry(queued_options_, "disable_synchronize_execution_providers", "1")))) {
      return false;
    }
    height = static_cast<uint32_t>(input_shape[2]);
    width = static_cast<uint32_t>(input_shape[3]);
    return true;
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
        || !Check(api->BindInput(binding->io, "image", binding->input_value))
        || !Check(api->BindOutput(binding->io, "inverse_depth", binding->output_value))) {
      binding->Reset();
      return false;
    }
    return true;
  }

  // The anchor worker uses default run options and its existing completion fence.
  bool Run(ID3D12Resource* input, ID3D12Resource* output) {
    Binding binding;
    return Bind(input, output, &binding) && Check(api->RunWithBinding(session, nullptr, binding.io));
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
