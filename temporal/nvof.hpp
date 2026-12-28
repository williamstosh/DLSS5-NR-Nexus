/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "../temporal_backend_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::nvof {

// Public Optical Flow SDK 5.0 interface declarations, adapted into a local
// namespace. No NVIDIA SDK or driver binary is redistributed.
// Sources: Common e6edbbd740d44610630c8c88e949df7504f1ea68 and
// D3D12 d250d5defd91670c8f62ad7a8b242c64216e38de in
// https://github.com/kibblerz/DLSS5-Reshade-AIO/tree/09301f5528e619e8b9ec17c257d167e2985f53b0/addon/include
/*
* This copyright notice applies to this header file only:
*
* Copyright (c) 2018-2023 NVIDIA Corporation
* Copyright (c) 2020-2023 NVIDIA Corporation (D3D12 interface)
*
* Permission is hereby granted, free of charge, to any person
* obtaining a copy of this software and associated documentation
* files (the "Software"), to deal in the Software without
* restriction, including without limitation the rights to use,
* copy, modify, merge, publish, distribute, sublicense, and/or sell
* copies of the software, and to permit persons to whom the
* software is furnished to do so, subject to the following
* conditions:
*
* The above copyright notice and this permission notice shall be
* included in all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
* OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
* NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
* HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
* WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
* OTHER DEALINGS IN THE SOFTWARE.
*/
namespace api {
typedef struct NvOFHandle_st            *NvOFHandle;
typedef struct NvOFGPUBufferHandle_st   *NvOFGPUBufferHandle;
typedef struct NVOFPrivDataHandle_st    *NvOFPrivDataHandle;

typedef enum _NV_OF_STATUS
{

    NV_OF_SUCCESS,

    NV_OF_ERR_OF_NOT_AVAILABLE,

    NV_OF_ERR_UNSUPPORTED_DEVICE,

    NV_OF_ERR_DEVICE_DOES_NOT_EXIST,

    NV_OF_ERR_INVALID_PTR,

    NV_OF_ERR_INVALID_PARAM,

    NV_OF_ERR_INVALID_CALL,

    NV_OF_ERR_INVALID_VERSION,

    NV_OF_ERR_OUT_OF_MEMORY,

    NV_OF_ERR_NOT_INITIALIZED,

    NV_OF_ERR_UNSUPPORTED_FEATURE,

   NV_OF_ERR_GENERIC,
} NV_OF_STATUS;

typedef enum _NV_OF_BOOL
{
    NV_OF_FALSE = 0,
    NV_OF_TRUE  = !NV_OF_FALSE
} NV_OF_BOOL;

typedef enum _NV_OF_CAPS
{
    NV_OF_CAPS_SUPPORTED_OUTPUT_GRID_SIZES,
    NV_OF_CAPS_SUPPORTED_HINT_GRID_SIZES,
    NV_OF_CAPS_SUPPORT_HINT_WITH_OF_MODE,
    NV_OF_CAPS_SUPPORT_HINT_WITH_ST_MODE,
    NV_OF_CAPS_WIDTH_MIN,
    NV_OF_CAPS_HEIGHT_MIN,
    NV_OF_CAPS_WIDTH_MAX,
    NV_OF_CAPS_HEIGHT_MAX,
    NV_OF_CAPS_SUPPORT_ROI,
    NV_OF_CAPS_SUPPORT_ROI_MAX_NUM,
    NV_OF_CAPS_SUPPORT_STEREO,
    NV_OF_CAPS_SUPPORT_MAX
} NV_OF_CAPS;

typedef enum _NV_OF_PERF_LEVEL
{
    NV_OF_PERF_LEVEL_UNDEFINED,
    NV_OF_PERF_LEVEL_SLOW = 5,
    NV_OF_PERF_LEVEL_MEDIUM = 10,
    NV_OF_PERF_LEVEL_FAST = 20,
    NV_OF_PERF_LEVEL_MAX
} NV_OF_PERF_LEVEL;

typedef enum _NV_OF_OUTPUT_VECTOR_GRID_SIZE
{
    NV_OF_OUTPUT_VECTOR_GRID_SIZE_UNDEFINED,
    NV_OF_OUTPUT_VECTOR_GRID_SIZE_1 = 1,
    NV_OF_OUTPUT_VECTOR_GRID_SIZE_2 = 2,
    NV_OF_OUTPUT_VECTOR_GRID_SIZE_4 = 4,
    NV_OF_OUTPUT_VECTOR_GRID_SIZE_MAX
} NV_OF_OUTPUT_VECTOR_GRID_SIZE;

typedef enum _NV_OF_HINT_VECTOR_GRID_SIZE
{
    NV_OF_HINT_VECTOR_GRID_SIZE_UNDEFINED,
    NV_OF_HINT_VECTOR_GRID_SIZE_1 = 1,
    NV_OF_HINT_VECTOR_GRID_SIZE_2 = 2,
    NV_OF_HINT_VECTOR_GRID_SIZE_4 = 4,
    NV_OF_HINT_VECTOR_GRID_SIZE_8 = 8,
    NV_OF_HINT_VECTOR_GRID_SIZE_MAX
} NV_OF_HINT_VECTOR_GRID_SIZE;

typedef enum _NV_OF_MODE
{
    NV_OF_MODE_UNDEFINED,
    NV_OF_MODE_OPTICALFLOW,
    NV_OF_MODE_STEREODISPARITY,
    NV_OF_MODE_MAX
} NV_OF_MODE;

typedef enum _NV_OF_BUFFER_USAGE
{
    NV_OF_BUFFER_USAGE_UNDEFINED,
    NV_OF_BUFFER_USAGE_INPUT,
    NV_OF_BUFFER_USAGE_OUTPUT,
    NV_OF_BUFFER_USAGE_HINT,
    NV_OF_BUFFER_USAGE_COST,
    NV_OF_BUFFER_USAGE_GLOBAL_FLOW,
    NV_OF_BUFFER_USAGE_MAX
} NV_OF_BUFFER_USAGE;

typedef enum _NV_OF_BUFFER_FORMAT
{
    NV_OF_BUFFER_FORMAT_UNDEFINED,
    NV_OF_BUFFER_FORMAT_GRAYSCALE8,
    NV_OF_BUFFER_FORMAT_NV12,
    NV_OF_BUFFER_FORMAT_ABGR8,
    NV_OF_BUFFER_FORMAT_SHORT,
    NV_OF_BUFFER_FORMAT_SHORT2,
    NV_OF_BUFFER_FORMAT_UINT,
    NV_OF_BUFFER_FORMAT_UINT8,
    NV_OF_BUFFER_FORMAT_MAX
} NV_OF_BUFFER_FORMAT;

typedef enum _NV_OF_STEREO_DISPARITY_RANGE
{
    NV_OF_STEREO_DISPARITY_RANGE_UNDEFINED,
    NV_OF_STEREO_DISPARITY_RANGE_128 = 128,
    NV_OF_STEREO_DISPARITY_RANGE_256 = 256,
    NV_OF_STEREO_DISPARITY_RANGE_MAX
} NV_OF_STEREO_DISPARITY_RANGE;

typedef enum _NV_OF_PRED_DIRECTION
{
    NV_OF_PRED_DIRECTION_FORWARD    = 0,
    NV_OF_PRED_DIRECTION_BOTH       = 2,
    NV_OF_PRED_DIRECTION_MAX
} NV_OF_PRED_DIRECTION;

typedef struct _NV_OF_FLOW_VECTOR
{
    int16_t                         flowx;
    int16_t                         flowy;
} NV_OF_FLOW_VECTOR;

typedef struct _NV_OF_STEREO_DISPARITY
{
    uint16_t                        disparity;
} NV_OF_STEREO_DISPARITY;

typedef struct _NV_OF_INIT_PARAMS
{
    uint32_t                        width;
    uint32_t                        height;
    NV_OF_OUTPUT_VECTOR_GRID_SIZE   outGridSize;
    NV_OF_HINT_VECTOR_GRID_SIZE     hintGridSize;
    NV_OF_MODE                      mode;
    NV_OF_PERF_LEVEL                perfLevel;
    NV_OF_BOOL                      enableExternalHints;
    NV_OF_BOOL                      enableOutputCost;
    NvOFPrivDataHandle              hPrivData;
    NV_OF_STEREO_DISPARITY_RANGE    disparityRange;
    NV_OF_BOOL                      enableRoi;
    NV_OF_PRED_DIRECTION            predDirection;
    NV_OF_BOOL                      enableGlobalFlow;
    NV_OF_BUFFER_FORMAT             inputBufferFormat;
} NV_OF_INIT_PARAMS;

typedef struct _NV_OF_BUFFER_DESCRIPTOR
{
    uint32_t                        width;
    uint32_t                        height;
    NV_OF_BUFFER_USAGE              bufferUsage;
    NV_OF_BUFFER_FORMAT             bufferFormat;

} NV_OF_BUFFER_DESCRIPTOR;

typedef struct _NV_OF_ROI_RECT
{
    uint32_t                        start_x;
    uint32_t                        start_y;
    uint32_t                        width;
    uint32_t                        height;
} NV_OF_ROI_RECT;

typedef NV_OF_STATUS(__stdcall* PFNNVOFINIT)(NvOFHandle, const NV_OF_INIT_PARAMS*);
typedef NV_OF_STATUS(__stdcall* PFNNVOFDESTROY)(NvOFHandle);
typedef NV_OF_STATUS(__stdcall* PFNNVOFGETLASTERROR)(NvOFHandle, char[], uint32_t*);
typedef NV_OF_STATUS(__stdcall* PFNNVOFGETCAPS)(NvOFHandle, NV_OF_CAPS, uint32_t*, uint32_t*);
typedef struct _NV_OF_FENCE_POINT
    {
        ID3D12Fence*                    fence;
        uint64_t                        value;
    } NV_OF_FENCE_POINT;

    typedef struct _NV_OF_REGISTER_RESOURCE_PARAMS_D3D12
    {
        ID3D12Resource*                 resource;
        NV_OF_FENCE_POINT               inputFencePoint;
        NvOFGPUBufferHandle*            hOFGpuBuffer;
        NV_OF_FENCE_POINT               outputFencePoint;
    } NV_OF_REGISTER_RESOURCE_PARAMS_D3D12;

    typedef struct _NV_OF_UNREGISTER_RESOURCE_PARAMS_D3D12
    {
        NvOFGPUBufferHandle             hOFGpuBuffer;
    } NV_OF_UNREGISTER_RESOURCE_PARAMS_D3D12;

    typedef struct _NV_OF_EXECUTE_INPUT_PARAMS_D3D12
    {
        NvOFGPUBufferHandle             inputFrame;
        NvOFGPUBufferHandle             referenceFrame;
        NvOFGPUBufferHandle             externalHints;
        NV_OF_BOOL                      disableTemporalHints;
        uint32_t                        padding;
        NvOFPrivDataHandle              hPrivData;
        uint32_t                        padding2;
        uint32_t                        numRois;
        NV_OF_ROI_RECT*                 roiData;
        uint32_t                        padding3;
        uint32_t                        numFencePoints;
        NV_OF_FENCE_POINT*              fencePoint;
    } NV_OF_EXECUTE_INPUT_PARAMS_D3D12;

    typedef struct _NV_OF_EXECUTE_OUTPUT_PARAMS_D3D12
    {
        NvOFGPUBufferHandle             outputBuffer;
        NvOFGPUBufferHandle             outputCostBuffer;
        NvOFPrivDataHandle              hPrivData;
        NvOFGPUBufferHandle             bwdOutputBuffer;
        NvOFGPUBufferHandle             bwdOutputCostBuffer;
        NvOFGPUBufferHandle             globalFlowBuffer;
        uint32_t                        padding[2];
        NV_OF_FENCE_POINT*              fencePoint;
    } NV_OF_EXECUTE_OUTPUT_PARAMS_D3D12;

    typedef NV_OF_STATUS(__stdcall* PFNNVCREATEOPTICALFLOWD3D12) (ID3D12Device* const pD3D12Device, NvOFHandle* hOFInstance);

    typedef NV_OF_STATUS(__stdcall* PFNNVOFGETSURFACEFORMATCOUNTD3D12) (NvOFHandle hOf, const NV_OF_BUFFER_USAGE bufUsage, const NV_OF_MODE ofMode, uint32_t* const pCount);

    typedef NV_OF_STATUS(__stdcall* PFNNVOFGETSURFACEFORMATD3D12) (NvOFHandle hOf, const NV_OF_BUFFER_USAGE bufUsage, const NV_OF_MODE ofMode, DXGI_FORMAT* const pFormat);

    typedef NV_OF_STATUS(__stdcall* PFNNVOFREGISTERRESOURCED3D12) (NvOFHandle hOf, NV_OF_REGISTER_RESOURCE_PARAMS_D3D12* registerParams);

    typedef NV_OF_STATUS(__stdcall* PFNNVOFUNREGISTERRESOURCED3D12) (NV_OF_UNREGISTER_RESOURCE_PARAMS_D3D12* unregisterParams);

    typedef NV_OF_STATUS(__stdcall* PFNNVOFEXECUTED3D12) (NvOFHandle hOf, const NV_OF_EXECUTE_INPUT_PARAMS_D3D12 *executeInParams, NV_OF_EXECUTE_OUTPUT_PARAMS_D3D12 *executeOutParams);

    typedef struct _NV_OF_D3D12_API_FUNCTION_LIST
    {
        PFNNVCREATEOPTICALFLOWD3D12                                nvCreateOpticalFlowD3D12;
        PFNNVOFINIT                                                nvOFInit;
        PFNNVOFGETSURFACEFORMATCOUNTD3D12                          nvOFGetSurfaceFormatCountD3D12;
        PFNNVOFGETSURFACEFORMATD3D12                               nvOFGetSurfaceFormatD3D12;
        PFNNVOFREGISTERRESOURCED3D12                               nvOFRegisterResourceD3D12;
        PFNNVOFUNREGISTERRESOURCED3D12                             nvOFUnregisterResourceD3D12;
        PFNNVOFEXECUTED3D12                                        nvOFExecuteD3D12;
        PFNNVOFDESTROY                                             nvOFDestroy;
        PFNNVOFGETLASTERROR                                        nvOFGetLastError;
        PFNNVOFGETCAPS                                             nvOFGetCaps;
    } NV_OF_D3D12_API_FUNCTION_LIST;
}  // namespace api


enum class Preset : uint32_t { SLOW = 5, MEDIUM = 10, FAST = 20 };
enum class Result : uint8_t { READY, WARMING, REPEATED, BUSY, UNSUPPORTED, INVALID_INPUT, FAILED };

struct FencePoint {
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;

  bool Complete() const {
    if (fence == nullptr || value == 0) return true;
    const auto completed = fence->GetCompletedValue();
    return completed == UINT64_MAX || completed >= value;
  }
};

struct Configuration {
  uint32_t width = 0, height = 0, grid = 4;
  Preset preset = Preset::MEDIUM;
  bool bidirectional = true, cost = true, temporal_hints = true;
};

struct Capabilities {
  uint32_t api_version = 0;
  uint32_t minimum_width = 0, minimum_height = 0, maximum_width = 0, maximum_height = 0;
  std::vector<uint32_t> grids;
  std::vector<DXGI_FORMAT> input_formats, vector_formats, cost_formats;

  uint32_t SupportedGridMask() const {
    uint32_t mask = 0;
    for (const auto grid : grids) {
      if (grid == 1 || grid == 2 || grid == 4) {
        mask |= grid;
      }
    }
    return mask;
  }
};

struct Surface {
  Microsoft::WRL::ComPtr<ID3D12Resource> texture;
  api::NvOFGPUBufferHandle registered = nullptr;
};

struct Frame {
  uint64_t generation = 0, sequence = 0;
  uint32_t current_input = 0, output_slot = 0;
  ID3D12Fence* producer_fence = nullptr;
  uint64_t producer_value = 0;
  bool reset = false;
};

struct Receipt {
  uint64_t generation = 0, sequence = 0, reference_sequence = 0;
  uint32_t slot = 0, grid = 0;
  ID3D12Resource* current_luma = nullptr;
  ID3D12Resource* previous_luma = nullptr;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* reverse_motion = nullptr;
  ID3D12Resource* cost = nullptr;
  ID3D12Resource* reverse_cost = nullptr;
  ID3D12Fence* fence = nullptr;
  uint64_t value = 0;
};

// One source/viewport owns a context and serializes calls. Its retirement
// owner retains it through every real conversion and output consumer.
struct Context {
  static constexpr uint32_t SLOT_COUNT = 3;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12Fence> completion;
  HMODULE library = nullptr;
  api::NV_OF_D3D12_API_FUNCTION_LIST functions{};
  api::NvOFHandle session = nullptr;
  Configuration configuration;
  Capabilities capabilities;
  std::array<Surface, 2> inputs;
  struct Output {
    Surface motion, reverse_motion, cost, reverse_cost;
    FencePoint consumer;
    uint64_t value = 0, generation = 0, sequence = 0;
    uint32_t current_input = 0, reference_input = 0;
    bool awaiting_consumer = false;
  };
  std::array<Output, SLOT_COUNT> outputs;
  struct Input {
    FencePoint producer, consumer;
    uint64_t last_read = 0, generation = 0, sequence = 0;
  };
  std::array<Input, 2> input_uses;
  uint64_t signaled = 0, bytes = 0;
  uint32_t previous_input = 0;
  bool initialized = false, history = false, reset_hints = true, failed = false;
  api::NV_OF_STATUS last_status = api::NV_OF_SUCCESS;
  HRESULT last_hresult = S_OK;
  const char* failure_reason = nullptr;

  Context() = default;
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;

  ~Context() {
    if (session != nullptr) {
      // Normal retirement has already reached these points. No device/queue
      // idle wait: only this context's registered resources are drained.
      const auto wait = [](const FencePoint& point) {
        if (point.Complete()) return;
        const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (event != nullptr) {
          if (SUCCEEDED(point.fence->SetEventOnCompletion(point.value, event))) {
            WaitForSingleObject(event, INFINITE);
          } else {
            while (!point.Complete()) Sleep(1);
          }
          CloseHandle(event);
        } else {
          while (!point.Complete()) Sleep(1);
        }
      };
      wait({completion, signaled});
      for (const auto& input : input_uses) {
        wait(input.producer);
        wait(input.consumer);
      }
      for (const auto& output : outputs) wait(output.consumer);
      const auto for_each_surface = [&](const auto& visit) {
        for (auto& input : inputs) visit(input);
        for (auto& output : outputs) {
          visit(output.motion);
          visit(output.reverse_motion);
          visit(output.cost);
          visit(output.reverse_cost);
        }
      };
      for_each_surface([&](Surface& surface) {
        if (surface.registered == nullptr) return;
        api::NV_OF_UNREGISTER_RESOURCE_PARAMS_D3D12 parameters{surface.registered};
        if (functions.nvOFUnregisterResourceD3D12(&parameters) == api::NV_OF_SUCCESS) {
          surface.registered = nullptr;
        }
      });
      // Release the app's textures after unregistering and before destroying
      // the NVOF session. If unregister failed, keep that texture alive
      // through session teardown.
      for_each_surface([](Surface& surface) {
        if (surface.registered == nullptr) {
          surface.texture.Reset();
        }
      });
      functions.nvOFDestroy(session);
      for_each_surface([](Surface& surface) { surface.texture.Reset(); });
    }
    if (library != nullptr) FreeLibrary(library);
  }

  bool ReadCaps(api::NV_OF_CAPS name, std::vector<uint32_t>* values) {
    uint32_t count = 0;
    last_status = functions.nvOFGetCaps(session, name, nullptr, &count);
    if (last_status != api::NV_OF_SUCCESS || count == 0 || count > 64) return false;
    values->resize(count);
    last_status = functions.nvOFGetCaps(session, name, values->data(), &count);
    if (last_status != api::NV_OF_SUCCESS || count == 0 || count > values->size()) {
      values->clear();
      return false;
    }
    values->resize(count);
    return true;
  }

  bool ReadFormats(api::NV_OF_BUFFER_USAGE usage, std::vector<DXGI_FORMAT>* formats) {
    uint32_t count = 0;
    last_status = functions.nvOFGetSurfaceFormatCountD3D12(session, usage, api::NV_OF_MODE_OPTICALFLOW, &count);
    if (last_status != api::NV_OF_SUCCESS || count == 0 || count > 64) return false;
    formats->resize(count);
    last_status = functions.nvOFGetSurfaceFormatD3D12(session, usage, api::NV_OF_MODE_OPTICALFLOW, formats->data());
    return last_status == api::NV_OF_SUCCESS;
  }

  bool CreateSurface(Surface* surface, uint32_t width, uint32_t height, DXGI_FORMAT format, bool writable) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC description{
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = width, .Height = height,
        .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {1, 0},
        .Flags = (writable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE)};
    last_hresult = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&surface->texture));
    if (FAILED(last_hresult)) return false;
    const auto allocation = device->GetResourceAllocationInfo(0, 1, &description);
    if (allocation.SizeInBytes == UINT64_MAX) return false;
    bytes += allocation.SizeInBytes;
    api::NV_OF_REGISTER_RESOURCE_PARAMS_D3D12 registration{
        .resource = surface->texture.Get(), .inputFencePoint = {completion.Get(), signaled},
        .hOFGpuBuffer = &surface->registered, .outputFencePoint = {completion.Get(), signaled + 1}};
    last_status = functions.nvOFRegisterResourceD3D12(session, &registration);
    if (last_status != api::NV_OF_SUCCESS) return false;
    ++signaled;
    return true;
  }

  Result Initialize(ID3D12Device* native_device, const Configuration& requested, bool fit_device_extent = false) {
    if (session != nullptr || library != nullptr) return Result::BUSY;
    if (native_device == nullptr || requested.width == 0 || requested.height == 0
        || !ValidNvofOutputGrid(requested.grid)
        || (requested.preset != Preset::SLOW && requested.preset != Preset::MEDIUM && requested.preset != Preset::FAST)) {
      return Result::INVALID_INPUT;
    }
    device = native_device;
    configuration = requested;
    library = LoadLibraryExW(L"nvofapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (library == nullptr) {
      last_hresult = HRESULT_FROM_WIN32(GetLastError());
      failure_reason = "nvof_driver_library_unavailable";
      return Result::UNSUPPORTED;
    }
    using GetMaximumVersion = api::NV_OF_STATUS(__stdcall*)(uint32_t*);
    using CreateInstance = api::NV_OF_STATUS(__stdcall*)(uint32_t, api::NV_OF_D3D12_API_FUNCTION_LIST*);
    const auto maximum_version = reinterpret_cast<GetMaximumVersion>(GetProcAddress(library, "NvOFGetMaxSupportedApiVersion"));
    const auto create = reinterpret_cast<CreateInstance>(GetProcAddress(library, "NvOFAPICreateInstanceD3D12"));
    if (maximum_version == nullptr || create == nullptr
        || (last_status = maximum_version(&capabilities.api_version)) != api::NV_OF_SUCCESS
        || capabilities.api_version < 0x50) {
      failure_reason = "nvof_api_5_unavailable";
      return Result::UNSUPPORTED;
    }
    last_status = create(0x50, &functions);
    if (last_status != api::NV_OF_SUCCESS || functions.nvCreateOpticalFlowD3D12 == nullptr
        || functions.nvOFInit == nullptr || functions.nvOFGetSurfaceFormatCountD3D12 == nullptr
        || functions.nvOFGetSurfaceFormatD3D12 == nullptr || functions.nvOFRegisterResourceD3D12 == nullptr
        || functions.nvOFUnregisterResourceD3D12 == nullptr || functions.nvOFExecuteD3D12 == nullptr
        || functions.nvOFDestroy == nullptr || functions.nvOFGetCaps == nullptr) {
      failure_reason = "nvof_api_functions_unavailable";
      return Result::UNSUPPORTED;
    }
    last_status = functions.nvCreateOpticalFlowD3D12(device.Get(), &session);
    if (last_status != api::NV_OF_SUCCESS || session == nullptr) {
      failure_reason = "nvof_device_unavailable";
      return Result::UNSUPPORTED;
    }
    std::vector<uint32_t> values;
    const auto read_dimension = [&](api::NV_OF_CAPS name, uint32_t* destination) {
      if (!ReadCaps(name, &values) || values.size() != 1) return false;
      *destination = values.front();
      return true;
    };
    if (!ReadCaps(api::NV_OF_CAPS_SUPPORTED_OUTPUT_GRID_SIZES, &capabilities.grids)
        || !read_dimension(api::NV_OF_CAPS_WIDTH_MIN, &capabilities.minimum_width)
        || !read_dimension(api::NV_OF_CAPS_HEIGHT_MIN, &capabilities.minimum_height)
        || !read_dimension(api::NV_OF_CAPS_WIDTH_MAX, &capabilities.maximum_width)
        || !read_dimension(api::NV_OF_CAPS_HEIGHT_MAX, &capabilities.maximum_height)
        || !ReadFormats(api::NV_OF_BUFFER_USAGE_INPUT, &capabilities.input_formats)
        || !ReadFormats(api::NV_OF_BUFFER_USAGE_OUTPUT, &capabilities.vector_formats)
        || (requested.cost && !ReadFormats(api::NV_OF_BUFFER_USAGE_COST, &capabilities.cost_formats))) {
      failure_reason = "nvof_capabilities_unavailable";
      return Result::UNSUPPORTED;
    }
    const auto contains = [](const auto& values, const auto& value) {
      return std::find(values.begin(), values.end(), value) != values.end();
    };
    if ((capabilities.SupportedGridMask() & requested.grid) == 0) {
      failure_reason = "nvof_grid_unsupported";
      return Result::UNSUPPORTED;
    }
    if (fit_device_extent) {
      constexpr uint32_t limit = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
      const auto minimum = [](uint32_t value) { return (std::clamp(value, 64u, limit + 1u) + 7u) & ~7u; };
      const auto maximum = [](uint32_t value) { return std::min(value, limit) & ~7u; };
      const auto min_w = minimum(capabilities.minimum_width), min_h = minimum(capabilities.minimum_height);
      const auto max_w = maximum(capabilities.maximum_width), max_h = maximum(capabilities.maximum_height);
      const auto min_scale = std::max(static_cast<double>(min_w) / requested.width, static_cast<double>(min_h) / requested.height);
      const auto max_scale = std::min(static_cast<double>(max_w) / requested.width, static_cast<double>(max_h) / requested.height);
      if (min_scale > max_scale) {
        failure_reason = "nvof_unsupported_source_aspect";
        return Result::UNSUPPORTED;
      }
      const auto scale = std::clamp(1., min_scale, max_scale);
      const auto round_step = [scale](uint32_t size, uint32_t lower, uint32_t upper) {
        return std::clamp(8u * static_cast<uint32_t>(size * scale / 8. + 0.5), lower, upper);
      };
      configuration.width = round_step(requested.width, min_w, max_w);
      configuration.height = round_step(requested.height, min_h, max_h);
    }
    if (configuration.width < capabilities.minimum_width || configuration.width > capabilities.maximum_width
        || configuration.height < capabilities.minimum_height || configuration.height > capabilities.maximum_height
        || !contains(capabilities.input_formats, DXGI_FORMAT_R8_UNORM)
        || !contains(capabilities.vector_formats, DXGI_FORMAT_R16G16_SINT)
        || (requested.cost && !contains(capabilities.cost_formats, DXGI_FORMAT_R8_UINT))) {
      failure_reason = "nvof_input_unsupported";
      return Result::UNSUPPORTED;
    }
    const api::NV_OF_INIT_PARAMS parameters{
        .width = configuration.width, .height = configuration.height,
        .outGridSize = static_cast<api::NV_OF_OUTPUT_VECTOR_GRID_SIZE>(requested.grid),
        .mode = api::NV_OF_MODE_OPTICALFLOW, .perfLevel = static_cast<api::NV_OF_PERF_LEVEL>(requested.preset),
        .enableOutputCost = (requested.cost ? api::NV_OF_TRUE : api::NV_OF_FALSE),
        .predDirection = (requested.bidirectional ? api::NV_OF_PRED_DIRECTION_BOTH : api::NV_OF_PRED_DIRECTION_FORWARD),
        .inputBufferFormat = api::NV_OF_BUFFER_FORMAT_GRAYSCALE8};
    last_status = functions.nvOFInit(session, &parameters);
    if (last_status != api::NV_OF_SUCCESS) {
      failure_reason = "nvof_requested_configuration_unsupported";
      return Result::UNSUPPORTED;
    }
    // Newly allocated COMMON surfaces have no producer work to wait for.
    signaled = 1;
    last_hresult = device->CreateFence(signaled, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&completion));
    if (FAILED(last_hresult)) {
      failure_reason = "nvof_completion_fence_failed";
      return Result::FAILED;
    }
    for (auto& input : inputs) {
      if (!CreateSurface(&input, configuration.width, configuration.height, DXGI_FORMAT_R8_UNORM, true)) {
        failure_reason = "nvof_input_allocation_failed";
        return Result::FAILED;
      }
    }
    const auto vector_width = (configuration.width + requested.grid - 1) / requested.grid;
    const auto vector_height = (configuration.height + requested.grid - 1) / requested.grid;
    for (auto& output : outputs) {
      if (!CreateSurface(&output.motion, vector_width, vector_height, DXGI_FORMAT_R16G16_SINT, false)
          || (requested.bidirectional && !CreateSurface(&output.reverse_motion, vector_width, vector_height, DXGI_FORMAT_R16G16_SINT, false))
          || (requested.cost && !CreateSurface(&output.cost, vector_width, vector_height, DXGI_FORMAT_R8_UINT, false))
          || (requested.cost && requested.bidirectional
              && !CreateSurface(&output.reverse_cost, vector_width, vector_height, DXGI_FORMAT_R8_UINT, false))) {
        failure_reason = "nvof_output_allocation_failed";
        return Result::FAILED;
      }
    }
    for (auto& input : input_uses) input.last_read = signaled;
    initialized = true;
    return Result::READY;
  }

  bool Idle() const {
    if (completion != nullptr && !FencePoint{completion, signaled}.Complete()) return false;
    return std::all_of(input_uses.begin(), input_uses.end(),
               [](const auto& input) { return input.producer.Complete() && input.consumer.Complete(); })
        && std::all_of(outputs.begin(), outputs.end(), [](const auto& output) { return !output.awaiting_consumer && output.consumer.Complete(); });
  }

  // Enqueue before conversion writes this input. The luma can also be read
  // by the previous output's confidence/densification pass.
  bool EnqueueInputWait(ID3D12CommandQueue* queue, uint32_t index) {
    if (!initialized || queue == nullptr || index >= inputs.size()) return false;
    Microsoft::WRL::ComPtr<ID3D12Device> owner;
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device.Get()) return false;
    if (std::any_of(outputs.begin(), outputs.end(), [index](const auto& output) {
          return output.awaiting_consumer && (output.current_input == index || output.reference_input == index);
        })) return false;
    const auto& input = input_uses[index];
    if (input.last_read != 0 && FAILED(last_hresult = queue->Wait(completion.Get(), input.last_read))) return false;
    if (input.consumer.fence != nullptr && input.consumer.value != 0
        && FAILED(last_hresult = queue->Wait(input.consumer.fence.Get(), input.consumer.value))) return false;
    return true;
  }

  Result Execute(const Frame& frame, Receipt* receipt) {
    if (receipt == nullptr) return Result::INVALID_INPUT;
    *receipt = {};
    if (!initialized || failed) return Result::FAILED;
    if (frame.current_input >= inputs.size() || frame.output_slot >= outputs.size()
        || frame.generation == 0 || frame.sequence == 0 || frame.producer_fence == nullptr
        || frame.producer_value == 0 || frame.producer_value == UINT64_MAX
        || frame.producer_fence == completion.Get()) return Result::INVALID_INPUT;
    Microsoft::WRL::ComPtr<ID3D12Device> owner;
    if (FAILED(frame.producer_fence->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device.Get()) return Result::INVALID_INPUT;
    auto& prior = input_uses[previous_input];
    if (history && !frame.reset && prior.generation == frame.generation) {
      if (prior.sequence == frame.sequence) return Result::REPEATED;
      if (frame.sequence < prior.sequence) return Result::INVALID_INPUT;
    }
    if (signaled == UINT64_MAX - 1) return Result::FAILED;
    auto& output = outputs[frame.output_slot];
    if (output.awaiting_consumer) return Result::BUSY;
    auto& current = input_uses[frame.current_input];
    const bool adjacent = history && !frame.reset && frame.current_input != previous_input
        && prior.generation == frame.generation && prior.sequence != UINT64_MAX && prior.sequence + 1 == frame.sequence;
    if (!adjacent) {
      current.producer = {frame.producer_fence, frame.producer_value};
      current.generation = frame.generation;
      current.sequence = frame.sequence;
      previous_input = frame.current_input;
      history = true;
      reset_hints = true;
      return Result::WARMING;
    }
    std::array<api::NV_OF_FENCE_POINT, 4> waits{};
    uint32_t count = 0;
    waits[count++] = {completion.Get(), signaled};
    waits[count++] = {frame.producer_fence, frame.producer_value};
    if (prior.producer.fence.Get() != frame.producer_fence || prior.producer.value != frame.producer_value) {
      waits[count++] = {prior.producer.fence.Get(), prior.producer.value};
    }
    if (output.consumer.fence != nullptr && output.consumer.value != 0) {
      waits[count++] = {output.consumer.fence.Get(), output.consumer.value};
    }
    const api::NV_OF_EXECUTE_INPUT_PARAMS_D3D12 input{
        .inputFrame = inputs[frame.current_input].registered, .referenceFrame = inputs[previous_input].registered,
        .disableTemporalHints = (reset_hints || !configuration.temporal_hints ? api::NV_OF_TRUE : api::NV_OF_FALSE),
        .numFencePoints = count, .fencePoint = waits.data()};
    api::NV_OF_FENCE_POINT ready{completion.Get(), signaled + 1};
    api::NV_OF_EXECUTE_OUTPUT_PARAMS_D3D12 result{
        .outputBuffer = output.motion.registered, .outputCostBuffer = output.cost.registered,
        .bwdOutputBuffer = output.reverse_motion.registered, .bwdOutputCostBuffer = output.reverse_cost.registered,
        .fencePoint = &ready};
    last_status = functions.nvOFExecuteD3D12(session, &input, &result);
    if (last_status != api::NV_OF_SUCCESS) {
      failed = true;
      history = false;
      failure_reason = "nvof_execute_failed";
      return Result::FAILED;
    }
    signaled = ready.value;
    const auto previous_sequence = prior.sequence;
    prior.last_read = current.last_read = signaled;
    current.producer = {frame.producer_fence, frame.producer_value};
    current.generation = frame.generation;
    current.sequence = frame.sequence;
    output.generation = frame.generation;
    output.sequence = frame.sequence;
    output.value = signaled;
    output.current_input = frame.current_input;
    output.reference_input = previous_input;
    output.awaiting_consumer = true;
    output.consumer = {};
    previous_input = frame.current_input;
    reset_hints = false;
    *receipt = {.generation = frame.generation, .sequence = frame.sequence, .reference_sequence = previous_sequence,
        .slot = frame.output_slot, .grid = configuration.grid,
        .current_luma = inputs[output.current_input].texture.Get(),
        .previous_luma = inputs[output.reference_input].texture.Get(), .motion = output.motion.texture.Get(),
        .reverse_motion = output.reverse_motion.texture.Get(), .cost = output.cost.texture.Get(),
        .reverse_cost = output.reverse_cost.texture.Get(), .fence = completion.Get(), .value = signaled};
    return Result::READY;
  }

  // The consumer returns registered inputs/vectors/cost to COMMON, then
  // signals this point after its real last read before the slot is reused.
  bool CommitConsumer(const Receipt& receipt, ID3D12Fence* fence, uint64_t value) {
    if (receipt.slot >= outputs.size() || fence == nullptr || value == 0 || value == UINT64_MAX
        || fence == completion.Get()) return false;
    auto& output = outputs[receipt.slot];
    if (!output.awaiting_consumer || output.generation != receipt.generation || output.sequence != receipt.sequence
        || output.value != receipt.value || receipt.fence != completion.Get()) return false;
    Microsoft::WRL::ComPtr<ID3D12Device> owner;
    if (FAILED(fence->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device.Get()) return false;
    for (const auto index : {output.current_input, output.reference_input}) {
      const auto& previous = input_uses[index].consumer;
      if (!previous.Complete() && (previous.fence.Get() != fence || previous.value > value)) return false;
    }
    output.consumer = {fence, value};
    input_uses[output.current_input].consumer = output.consumer;
    input_uses[output.reference_input].consumer = output.consumer;
    output.awaiting_consumer = false;
    return true;
  }

  // Only for a consumer recording the owner proved was never submitted.
  bool CancelConsumer(const Receipt& receipt) {
    if (receipt.slot >= outputs.size()) return false;
    auto& output = outputs[receipt.slot];
    if (!output.awaiting_consumer || output.generation != receipt.generation || output.sequence != receipt.sequence
        || output.value != receipt.value || receipt.fence != completion.Get()) return false;
    output.awaiting_consumer = false;
    return true;
  }

  void ResetHistory() {
    history = false;
    reset_hints = true;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::nvof