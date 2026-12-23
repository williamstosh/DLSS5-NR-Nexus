/* Copyright (C) 2026. SPDX-License-Identifier: MIT */

// Synthetic CUDA kernel regression/performance test. No game or vendor model runtime.
#include <cuda.h>
#include <cuda_runtime.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "../shaders/xefg_tensor/xefg_cuda_params.h"

namespace {
void Check(cudaError_t result) {
  if (result != cudaSuccess) throw std::runtime_error(cudaGetErrorString(result));
}
void Check(CUresult result) {
  if (result == CUDA_SUCCESS) return;
  const char* message = nullptr;
  cuGetErrorString(result, &message);
  throw std::runtime_error(message ? message : "CUDA driver error");
}
unsigned Divide(unsigned n, unsigned d) { return (n + d - 1) / d; }

enum class Family { CONV, POOL, DECODER, FLOW };
struct Layer {
  const char* name;
  Family family;
  unsigned width, height, inputs, outputs, group_w, group_h, tile_w, tile_h, grid_z;
  unsigned sm120_tile = 0, sm120_grid = 0;
};
// Fourteen workloads across the thirteen included CUDA layer identities.
// The one repeated decoder workload is timed at both sizes.
constexpr Layer LAYERS[]{
    {"aa016078", Family::POOL, 960, 540, 1, 1, 16, 16, 8, 16, 1},
    {"198d6bf8", Family::POOL, 480, 270, 1, 2, 4, 16, 8, 8, 1},
    {"dcd8becf", Family::POOL, 240, 135, 2, 4, 4, 8, 8, 16, 2},
    {"efbe3788", Family::POOL, 120, 68, 4, 8, 8, 4, 8, 8, 4},
    {"50f0c205", Family::CONV, 120, 68, 8, 4, 16, 16, 16, 4, 4},
    {"a3c3caa1", Family::CONV, 240, 135, 4, 2, 16, 8, 16, 8, 1},
    {"9481d452", Family::CONV, 960, 540, 1, 1, 8, 8, 16, 16, 1},
    {"06e97933", Family::CONV, 480, 270, 2, 1, 8, 8, 16, 16, 1},
    {"3ed03daf", Family::DECODER, 960, 540, 1, 1, 16, 32, 16, 16, 1},
    {"3ed03daf", Family::DECODER, 1920, 1080, 1, 1, 16, 32, 16, 16, 1},
    {"748b0baf", Family::DECODER, 240, 135, 4, 4, 8, 16, 16, 8, 1},
    {"cb391582", Family::DECODER, 480, 270, 2, 2, 32, 8, 16, 16, 1},
    {"fc1b8a04", Family::FLOW, 60, 34, 28, 28, 8, 8, 16, 8, 7, 4, 14},
    {"flow16_acc17", Family::FLOW, 240, 135, 4, 4, 8, 8, 16, 8, 2},
};

struct Geometry { unsigned tile_height, grid_z; };
struct GeometryOverride { std::string name; Geometry geometry; };
struct Context {
  std::vector<cudaArray_t> arrays;
  std::vector<cudaTextureObject_t> textures;
  std::vector<cudaSurfaceObject_t> surfaces;
  std::vector<void*> buffers;
  ~Context() {
    for (auto texture : textures) cudaDestroyTextureObject(texture);
    for (auto surface : surfaces) cudaDestroySurfaceObject(surface);
    for (auto array : arrays) cudaFreeArray(array);
    for (auto buffer : buffers) cudaFree(buffer);
  }

  cudaArray_t Array(unsigned width, unsigned height, unsigned slices, unsigned components,
                    const std::vector<uint32_t>& data, bool writable) {
    if (data.size() != size_t(width) * height * slices * components) throw std::runtime_error("array size");
    const auto format = components == 2 ? cudaCreateChannelDesc<uint2>() : cudaCreateChannelDesc<uint4>();
    auto extent = make_cudaExtent(width, height, slices);
    cudaArray_t array{};
    Check(cudaMalloc3DArray(&array, &format, extent, cudaArrayLayered | (writable ? cudaArraySurfaceLoadStore : 0)));
    arrays.push_back(array);
    cudaMemcpy3DParms copy{};
    copy.srcPtr = make_cudaPitchedPtr(const_cast<uint32_t*>(data.data()), width * components * sizeof(uint32_t), width, height);
    copy.dstArray = array;
    copy.extent = extent;
    copy.kind = cudaMemcpyHostToDevice;
    Check(cudaMemcpy3D(&copy));
    return array;
  }

  cudaTextureObject_t Texture(cudaArray_t array) {
    cudaResourceDesc resource{};
    resource.resType = cudaResourceTypeArray;
    resource.res.array.array = array;
    cudaTextureDesc sampling{};
    sampling.addressMode[0] = sampling.addressMode[1] = cudaAddressModeBorder;
    sampling.filterMode = cudaFilterModePoint;
    sampling.readMode = cudaReadModeElementType;
    cudaTextureObject_t object{};
    Check(cudaCreateTextureObject(&object, &resource, &sampling, nullptr));
    textures.push_back(object);
    return object;
  }

  cudaTextureObject_t Buffer(const std::vector<uint32_t>& data) {
    void* ptr = nullptr;
    Check(cudaMalloc(&ptr, data.size() * sizeof(uint32_t)));
    buffers.push_back(ptr);
    Check(cudaMemcpy(ptr, data.data(), data.size() * sizeof(uint32_t), cudaMemcpyHostToDevice));
    cudaResourceDesc resource{};
    resource.resType = cudaResourceTypeLinear;
    resource.res.linear.devPtr = ptr;
    resource.res.linear.desc = cudaCreateChannelDesc<uint4>();
    resource.res.linear.sizeInBytes = data.size() * sizeof(uint32_t);
    cudaTextureDesc sampling{};
    sampling.readMode = cudaReadModeElementType;
    cudaTextureObject_t object{};
    Check(cudaCreateTextureObject(&object, &resource, &sampling, nullptr));
    textures.push_back(object);
    return object;
  }

  cudaSurfaceObject_t Surface(cudaArray_t array) {
    cudaResourceDesc resource{};
    resource.resType = cudaResourceTypeArray;
    resource.res.array.array = array;
    cudaSurfaceObject_t object{};
    Check(cudaCreateSurfaceObject(&object, &resource));
    surfaces.push_back(object);
    return object;
  }
};
struct Modules {
  CUmodule a = nullptr, b = nullptr;
  ~Modules() { if (a) cuModuleUnload(a); if (b) cuModuleUnload(b); }
};
struct Events {
  cudaEvent_t begin = nullptr, end = nullptr;
  ~Events() { if (begin) cudaEventDestroy(begin); if (end) cudaEventDestroy(end); }
};

std::vector<uint32_t> Words(size_t count, std::mt19937& rng, uint32_t mask = 0xffffffffu) {
  std::vector<uint32_t> result(count);
  for (auto& word : result) word = static_cast<uint32_t>(rng()) & mask;
  return result;
}
std::vector<uint32_t> Read(cudaArray_t array, unsigned width, unsigned height, unsigned layers, unsigned components) {
  std::vector<uint32_t> data(size_t(width) * height * layers * components);
  cudaMemcpy3DParms copy{};
  copy.srcArray = array;
  copy.dstPtr = make_cudaPitchedPtr(data.data(), width * components * sizeof(uint32_t), width, height);
  copy.extent = make_cudaExtent(width, height, layers);
  copy.kind = cudaMemcpyDeviceToHost;
  Check(cudaMemcpy3D(&copy));
  return data;
}

void Run(const Layer& layer, Geometry baseline, Geometry candidate, const Modules& module, unsigned mode, unsigned repeats) {
  const bool flow = layer.family == Family::FLOW, pooling = layer.family == Family::POOL;
  const bool decoder = layer.family == Family::DECODER, flow8 = flow && layer.outputs == 28;
  const unsigned components = flow8 ? 2u : 4u;
  const unsigned width = mode == 0 ? layer.width : 167, height = mode == 0 ? layer.height : 95;
  const unsigned logical_w = mode == 2 ? width - 3 : width, logical_h = mode == 2 ? height - 2 : height;
  const unsigned dispatch_w = Divide(width, layer.group_w) * layer.group_w;
  const unsigned dispatch_h = Divide(height, layer.group_h) * layer.group_h;
  const unsigned output_w = mode ? dispatch_w + 5 : width;
  const unsigned output_h = (mode ? dispatch_h + 7 : height) + (flow ? 1u : 0u);
  const unsigned input_w = pooling ? 2 * width : decoder ? Divide(width, 2) : width;
  const unsigned input_h = pooling ? 2 * height : decoder ? Divide(height, 2) : height + (flow ? 1 : 0);
  const unsigned seed = 12345u + mode;
  std::mt19937 rng(seed);
  Context resources;
  XefgCudaParams p{};
  const auto input = Words(size_t(input_w) * input_h * layer.inputs * components, rng, mode ? 0xffffffffu : 0x7f7f7f7fu);
  p.input = resources.Texture(resources.Array(input_w, input_h, layer.inputs, components, input, false));
  if (decoder) {
    const auto skip = Words(size_t(width) * height * layer.inputs * 4, rng);
    p.skip = resources.Texture(resources.Array(width, height, layer.inputs, 4, skip, false));
    p.constants[0] = logical_w;
    p.constants[1] = logical_h;
  }
  const unsigned channels = flow8 ? 8u : 16u;
  const unsigned weight_words = flow ? layer.outputs * (flow8 ? layer.inputs / 2 : layer.inputs) * 36 * (channels / 4) * 4
                                    : layer.inputs * layer.outputs * 144 * 4;
  p.weights = resources.Buffer(Words(weight_words, rng));
  std::vector<uint32_t> scale(layer.outputs * channels), bias(scale.size());
  if (flow) {
    p.constants[2] = width;
    p.constants[3] = height;
    p.constants[4] = logical_w;
    p.constants[5] = logical_h;
    p.constants[9] = 139;
    p.constants[10] = 13u | (12u << 8);
    for (unsigned i = 0; i < scale.size(); ++i) {
      scale[i] = static_cast<uint32_t>(int(rng() % 100001) - 50000);
      bias[i] = 100 + rng() % 400;
    }
  } else {
    for (unsigned i = 0; i < scale.size(); ++i) {
      scale[i] = std::bit_cast<uint32_t>(float(0.0001 + (rng() % 100) * 0.000003) / layer.inputs);
      bias[i] = std::bit_cast<uint32_t>(float(int(rng() % 121) - 40));
    }
  }
  p.scale = resources.Buffer(scale);
  p.bias = resources.Buffer(bias);
  p.limitW = dispatch_w;
  p.limitH = dispatch_h;

  constexpr uint32_t POISON = 0xdeadbeef;
  std::vector<uint32_t> initial(size_t(output_w) * output_h * layer.outputs * components, POISON);
  std::array<cudaArray_t, 2> arrays{};
  std::array<cudaSurfaceObject_t, 2> surfaces{};
  std::array<CUfunction, 2> functions{};
  std::array<Geometry, 2> geometries{baseline, candidate};
  const auto name = std::string("L_") + layer.name;
  for (unsigned i = 0; i < arrays.size(); ++i) {
    arrays[i] = resources.Array(output_w, output_h, layer.outputs, components, initial, true);
    surfaces[i] = resources.Surface(arrays[i]);
    Check(cuModuleGetFunction(&functions[i], i ? module.b : module.a, name.c_str()));
  }

  const auto launch = [&](unsigned i) {
    p.output = surfaces[i];
    void* params[]{&p};
    const auto g = geometries[i];
    Check(cuLaunchKernel(functions[i], Divide(dispatch_w, layer.tile_w), Divide(dispatch_h, g.tile_height), g.grid_z,
                         128, 1, 1, 0, nullptr, params, nullptr));
  };
  Events events;
  Check(cudaEventCreate(&events.begin));
  Check(cudaEventCreate(&events.end));
  std::array<std::vector<float>, 2> timings;
  // Alternate AB/BA and discard two initial pairs.
  const unsigned rounds = mode ? 1u : 14u;
  const unsigned count = mode ? 1u : repeats;
  for (unsigned round = 0; round < rounds; ++round) {
    for (unsigned index = 0; index < 2; ++index) {
      const auto arm = index ^ (round & 1);
      launch(arm);
      Check(cudaEventRecord(events.begin));
      for (unsigned trial = 0; trial < count; ++trial) launch(arm);
      Check(cudaEventRecord(events.end));
      Check(cudaEventSynchronize(events.end));
      float elapsed_ms = 0;
      Check(cudaEventElapsedTime(&elapsed_ms, events.begin, events.end));
      if (round >= 2) timings[arm].push_back(elapsed_ms * 1000 / count);
    }
  }
  auto actual_a = Read(arrays[0], output_w, output_h, layer.outputs, components);
  auto actual_b = Read(arrays[1], output_w, output_h, layer.outputs, components);
  size_t different = 0, written = 0, varied = 0, bad_footprint = 0;
  uint32_t first_written = 0;
  for (unsigned layer_index = 0; layer_index < layer.outputs; ++layer_index)
    for (unsigned y = 0; y < output_h; ++y)
      for (unsigned x = 0; x < output_w; ++x)
        for (unsigned component = 0; component < components; ++component) {
          const auto i = ((size_t(layer_index) * output_h + y) * output_w + x) * components + component;
          const bool inside = flow ? x < logical_w && y > 0 && y <= logical_h : x < dispatch_w && y < dispatch_h;
          different += actual_a[i] != actual_b[i];
          if (actual_a[i] != POISON) {
            if (!written) first_written = actual_a[i];
            ++written;
            varied += actual_a[i] != first_written;
          }
          bad_footprint += (actual_a[i] != POISON) != inside || (actual_b[i] != POISON) != inside;
        }
  const auto quantile = [&](unsigned arm, unsigned percent) {
    auto& values = timings[arm];
    if (values.empty()) return 0.f;
    std::ranges::sort(values);
    return values[(values.size() * percent + 99) / 100 - 1];
  };
  std::printf("%s,%u,%u,%u,%zu,%zu,%zu,%zu,", layer.name, width, height, mode,
              written, varied, different, bad_footprint);
  if (mode == 0) {
    std::printf("%.3f,%.3f,%.3f,%.3f\n", quantile(0, 50), quantile(1, 50), quantile(0, 95), quantile(1, 95));
  } else {
    std::puts(",,,");
  }
  if (different || bad_footprint || !written || !varied) throw std::runtime_error("kernel regression");
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc < 4) throw std::runtime_error("arguments: baseline.fatbin candidate.fatbin repeats [layer=tile,grid ...]");
    const int repeats = std::stoi(argv[3]);
    if (repeats < 2 || repeats > 1000) throw std::runtime_error("invalid repeat count");
    int gpu = 0;
    Check(cudaSetDevice(gpu));
    Check(cudaFree(nullptr));
    cudaDeviceProp props{};
    Check(cudaGetDeviceProperties(&props, gpu));
    int driver = 0, runtime = 0;
    Check(cudaDriverGetVersion(&driver));
    Check(cudaRuntimeGetVersion(&runtime));
    std::fprintf(stderr, "CUDA device: %s, SM %d.%d, runtime %d, driver API %d\n",
                 props.name, props.major, props.minor, runtime, driver);
    Modules modules;
    // Load only app-owned CUDA artifacts supplied by the caller. No vendor DLL.
    const auto load = [](std::filesystem::path path, CUmodule* module) {
      auto size = std::filesystem::file_size(path);
      std::vector<char> bytes(static_cast<size_t>(size));
      FILE* f = nullptr;
      if (_wfopen_s(&f, path.c_str(), L"rb") || !f) throw std::runtime_error("fatbin open");
      const auto read = std::fread(bytes.data(), 1, bytes.size(), f);
      std::fclose(f);
      if (read != bytes.size()) throw std::runtime_error("fatbin read");
      Check(cuModuleLoadData(module, bytes.data()));
    };
    load(argv[1], &modules.a);
    load(argv[2], &modules.b);
    std::vector<GeometryOverride> overrides;
    for (int i = 4; i < argc; ++i) {
      const auto option = std::filesystem::path(argv[i]).string();
      const auto eq = option.find('='), comma = option.find(',');
      if (eq == std::string::npos || comma == std::string::npos || comma <= eq) throw std::runtime_error("invalid candidate geometry");
      const auto id = option.substr(0, eq);
      const int h = std::stoi(option.substr(eq + 1, comma - eq - 1)), z = std::stoi(option.substr(comma + 1));
      if (h < 4 || h > 32 || z < 1 || z > 64 || h % 4 != 0
          || std::none_of(std::begin(LAYERS), std::end(LAYERS), [&](auto& l) { return id == l.name; }))
        throw std::runtime_error("geometry outside supported range");
      overrides.push_back({id, {static_cast<unsigned>(h), static_cast<unsigned>(z)}});
    }
    std::puts("layer,width,height,case,written_words,varied_words,different_words,bad_footprint_words,baseline_p50_us,candidate_p50_us,baseline_p95_us,candidate_p95_us");
    std::vector<std::string_view> checked;
    for (const auto& layer : LAYERS) {
      const bool tuned = props.major == 12 && props.minor == 0 && layer.sm120_tile;
      Geometry a{tuned ? layer.sm120_tile : layer.tile_h, tuned ? layer.sm120_grid : layer.grid_z};
      Geometry b = a;
      for (const auto& change : overrides) if (change.name == layer.name) b = change.geometry;
      Run(layer, a, b, modules, 0, repeats);
      if (std::ranges::find(checked, layer.name) == checked.end()) {
        for (unsigned mode : {1u, 2u}) Run(layer, a, b, modules, mode, repeats);
        checked.emplace_back(layer.name);
      }
    }
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
