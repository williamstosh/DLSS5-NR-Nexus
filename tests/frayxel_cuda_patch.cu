// SPDX-License-Identifier: MIT
//
// Lower bound / favorable matrix-reuse experiment, NOT a Frayxel implementation.
// 16 reference patches x 16 shared candidate patches, 25 samples padded to 32.
// Actual Frayxel evaluates center-specific candidates, so its tile reuse is worse.
#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include <mma.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

namespace {
using namespace nvcuda;
constexpr int TILE = 16;
constexpr int TAPS = 25;
constexpr int PADDED = 32;
constexpr int GROUPS = 4096;

void Check(cudaError_t status) {
  if (status != cudaSuccess) {
    std::fprintf(stderr, "%s\n", cudaGetErrorString(status));
    std::exit(1);
  }
}

template <class T>
struct Buffer {
  T* ptr = nullptr;
  explicit Buffer(size_t count) { Check(cudaMalloc(&ptr, count * sizeof(T))); }
  ~Buffer() { cudaFree(ptr); }
};

template <bool squared>
__global__ void DirectPatch(const half* reference, const half* candidates, float* output) {
  const unsigned group = blockIdx.x;
  const unsigned row = threadIdx.x / TILE;
  const unsigned col = threadIdx.x % TILE;
  const auto* a = reference + (group * TILE + row) * PADDED;
  const auto* b = candidates + (group * TILE + col) * PADDED;
  float score = 0;
  #pragma unroll
  for (unsigned k = 0; k < TAPS; ++k) {
    const float d = __half2float(a[k]) - __half2float(b[k]);
    if constexpr (squared) score = fmaf(d, d, score);
    else score += fabsf(d);
  }
  output[group * TILE * TILE + row * TILE + col] = score;
}

__global__ void MatrixPatch(const half* reference, const half* candidates, float* output) {
  const unsigned group = blockIdx.x;
  const half* a = reference + group * TILE * PADDED;
  const half* b = candidates + group * TILE * PADDED;
  const unsigned thread = threadIdx.x;
  wmma::fragment<wmma::matrix_a, TILE, TILE, TILE, half, wmma::row_major> left;
  wmma::fragment<wmma::matrix_b, TILE, TILE, TILE, half, wmma::col_major> right;
  wmma::fragment<wmma::accumulator, TILE, TILE, TILE, float> acc;
  wmma::fill_fragment(acc, 0.f);
  #pragma unroll
  for (unsigned k = 0; k < PADDED; k += TILE) {
    wmma::load_matrix_sync(left, a + k, PADDED);
    wmma::load_matrix_sync(right, b + k, PADDED);
    wmma::mma_sync(acc, left, right, acc);
  }
  __shared__ __align__(32) float dots[TILE * TILE];
  __shared__ float norms[TILE * 2];
  wmma::store_matrix_sync(dots, acc, TILE, wmma::mem_row_major);
  float norm = 0;
  const unsigned patch = thread % TILE;
  const auto* values = (thread < TILE ? a : b) + patch * PADDED;
  #pragma unroll
  for (unsigned k = 0; k < TAPS; ++k) {
    const float x = __half2float(values[k]);
    norm = fmaf(x, x, norm);
  }
  norms[thread] = norm;
  __syncwarp();
  for (unsigned i = thread; i < TILE * TILE; i += 32) {
    const unsigned row = i / TILE;
    const unsigned col = i % TILE;
    output[group * TILE * TILE + i] = fmaxf(0.f, norms[row] + norms[TILE + col] - 2.f * dots[i]);
  }
}

}  // namespace

int main() {
  int device_count = 0;
  Check(cudaGetDeviceCount(&device_count));
  if (!device_count) return 2;
  int device = 0;
  Check(cudaSetDevice(device));
  cudaDeviceProp props{};
  Check(cudaGetDeviceProperties(&props, device));
  std::printf("GPU=%s CC=%d.%d groups=%d comparisons=%d taps=%d\n", props.name, props.major, props.minor,
    GROUPS, GROUPS * TILE * TILE, TAPS);

  constexpr size_t INPUT_N = size_t(GROUPS) * TILE * PADDED;
  constexpr size_t OUTPUT_N = size_t(GROUPS) * TILE * TILE;
  std::vector<half> a(INPUT_N), b(INPUT_N);
  std::mt19937 gen(20261225);
  std::uniform_real_distribution<float> distribution(0.f, 1.f);
  std::normal_distribution<float> noise(0.f, .15f);
  for (int group = 0; group < GROUPS; ++group) {
    std::array<float, TAPS> seed{};
    for (auto& value : seed) value = distribution(gen);
    for (int m = 0; m < TILE; ++m) {
      for (int k = 0; k < PADDED; ++k) {
        const auto ix = (group * TILE + m) * PADDED + k;
        if (k < TAPS) {
          a[ix] = __float2half(std::clamp(seed[k] + noise(gen), 0.f, 1.f));
          b[ix] = __float2half(std::clamp(seed[k] + noise(gen), 0.f, 1.f));
        } else {
          a[ix] = b[ix] = __float2half(0.f);
        }
      }
    }
  }
  Buffer<half> d_a(INPUT_N), d_b(INPUT_N);
  Buffer<float> sad(OUTPUT_N), l2(OUTPUT_N), tensor(OUTPUT_N);
  Check(cudaMemcpy(d_a.ptr, a.data(), INPUT_N * sizeof(half), cudaMemcpyHostToDevice));
  Check(cudaMemcpy(d_b.ptr, b.data(), INPUT_N * sizeof(half), cudaMemcpyHostToDevice));
  auto launch = [&](int mode) {
    switch (mode) {
      case 0: DirectPatch<false><<<GROUPS, 256>>>(d_a.ptr, d_b.ptr, sad.ptr); break;
      case 1: DirectPatch<true><<<GROUPS, 256>>>(d_a.ptr, d_b.ptr, l2.ptr); break;
      case 2: MatrixPatch<<<GROUPS, 32>>>(d_a.ptr, d_b.ptr, tensor.ptr); break;
    }
    Check(cudaGetLastError());
  };
  for (int i = 0; i < 9; ++i) launch(i % 3);
  Check(cudaDeviceSynchronize());
  cudaEvent_t start{}, end{};
  Check(cudaEventCreate(&start));
  Check(cudaEventCreate(&end));
  std::vector<float> elapsed[3];
  for (int round = 0; round < 15; ++round) {
    for (int index = 0; index < 3; ++index) {
      const auto mode = (round + index) % 3;
      Check(cudaEventRecord(start));
      for (int iter = 0; iter < 20; ++iter) launch(mode);
      Check(cudaEventRecord(end));
      Check(cudaEventSynchronize(end));
      float ms;
      Check(cudaEventElapsedTime(&ms, start, end));
      elapsed[mode].push_back(ms / 20.f);
    }
  }
  Check(cudaEventDestroy(start));
  Check(cudaEventDestroy(end));
  const char* names[]{"cuda_sad", "cuda_l2", "wmma_l2"};
  for (int mode = 0; mode < 3; ++mode) {
    auto& values = elapsed[mode];
    std::sort(values.begin(), values.end());
    std::printf("%s median_ms=%.6f min_ms=%.6f max_ms=%.6f\n", names[mode],
      values[values.size()/2], values.front(), values.back());
  }

  std::vector<float> cpu_sad(OUTPUT_N), cpu_l2(OUTPUT_N), cpu_tensor(OUTPUT_N);
  Check(cudaMemcpy(cpu_sad.data(), sad.ptr, OUTPUT_N * sizeof(float), cudaMemcpyDeviceToHost));
  Check(cudaMemcpy(cpu_l2.data(), l2.ptr, OUTPUT_N * sizeof(float), cudaMemcpyDeviceToHost));
  Check(cudaMemcpy(cpu_tensor.data(), tensor.ptr, OUTPUT_N * sizeof(float), cudaMemcpyDeviceToHost));
  float max_error = 0;
  for (size_t i = 0; i < OUTPUT_N; ++i) {
    max_error = std::max(max_error, std::abs(cpu_l2[i] - cpu_tensor[i]));
  }
  size_t sad_vs_l2 = 0, l2_vs_tensor = 0;
  for (size_t i = 0; i < OUTPUT_N; i += TILE) {
    const auto best = [&](const std::vector<float>& values) {
      return std::min_element(values.begin()+i, values.begin()+i+TILE) - (values.begin()+i);
    };
    if (best(cpu_sad) != best(cpu_l2)) ++sad_vs_l2;
    if (best(cpu_l2) != best(cpu_tensor)) ++l2_vs_tensor;
  }
  std::printf("rows=%zu sad_vs_l2_winners=%zu l2_vs_tensor_winners=%zu l2_tensor_max_abs=%.8f\n",
    OUTPUT_N/TILE, sad_vs_l2, l2_vs_tensor, max_error);
  return (max_error < .001f && l2_vs_tensor < OUTPUT_N / TILE / 100 ? 0 : 1);
}
