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
#include <string_view>
#include <system_error>
#include <utility>
#include "../brand.h"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

enum class DepthGraph { NONE, PACKED, STOCK };
enum class DepthGraphPreference { PREFER_PACKED, STOCK_ONLY };

struct DepthSession {
  static constexpr wchar_t ORIGINAL_GRAPH[] = L"depth-anything-v2-small.onnx";
  static constexpr wchar_t PACKED_ATTENTION_GRAPH[] = L"depth-anything-v2-small-xefg.onnx";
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
  DepthGraph graph = DepthGraph::NONE;
  std::string packed_error;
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
                  DepthGraphPreference preference = DepthGraphPreference::PREFER_PACKED) {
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

    constexpr uint32_t model_height = 294, model_width = 518;
    const auto try_graph = [&](const wchar_t* file, bool require_dml) {
      const auto path = assets / file;
      std::error_code file_error;
      if (!std::filesystem::is_regular_file(path, file_error)) {
        error = (file_error ? file_error.message() : "Model file missing or not a regular file");
        return false;
      }
      OrtSessionOptions* options = nullptr;
      if (!Check(api->CreateSessionOptions(&options))) return false;
      const auto release_options = [this](OrtSessionOptions* value) { api->ReleaseSessionOptions(value); };
      const std::unique_ptr<OrtSessionOptions, decltype(release_options)> option_owner(options, release_options);
      OrtSession* candidate = nullptr;
      if (!Check(api->DisableMemPattern(options))
          || !Check(api->SetSessionExecutionMode(options, ORT_SEQUENTIAL))
          || !Check(api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL))
          || (require_dml && !Check(api->AddSessionConfigEntry(options, "session.disable_cpu_ep_fallback", "1")))
          || !Check(dml_api->SessionOptionsAppendExecutionProvider_DML1(options, dml_device.Get(), queue.Get()))
          || !Check(api->CreateSession(environment, path.c_str(), options, &candidate))) return false;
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
          error = "Depth graph must bind FP32 image [1,3,294,518] and inverse_depth [1,294,518]";
        }
        return false;
      }
      session = session_owner.release();
      return true;
    };

    // The packed operator must be supported by DirectML. Stock keeps the
    // worker's existing provider policy and the queued path's GPU-only policy.
    if (preference == DepthGraphPreference::PREFER_PACKED) {
      if (try_graph(PACKED_ATTENTION_GRAPH, true)) {
        graph = DepthGraph::PACKED;
      } else {
        packed_error = std::move(error);
        error.clear();
      }
    }
    if (graph == DepthGraph::NONE) {
      if (!try_graph(ORIGINAL_GRAPH, gpu_only)) return false;
      graph = DepthGraph::STOCK;
    }
    height = model_height;
    width = model_width;
    return true;
  }

  void ReportSelection(std::string_view purpose) const {
    std::string message = "[" NR_NEXUS_NAME "] DA2 ";
    message += purpose;
    switch (graph) {
      case DepthGraph::PACKED: message += " selected packed attention (depth-anything-v2-small-xefg.onnx)"; break;
      case DepthGraph::STOCK:  message += " selected stock (depth-anything-v2-small.onnx)"; break;
      case DepthGraph::NONE:   message += " unavailable; " + error; break;
    }
    if (!packed_error.empty()) {
      message += "; packed attention rejected: " + packed_error;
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
