// SPDX-License-Identifier: MIT
// Offline Frayxel full-pipeline experiment only. Not used in game builds.
#include <cuda_fp16.h>
#include <cuda_runtime.h>
#include <mma.h>
using namespace nvcuda;
struct Params {
  const unsigned char* src;
  unsigned char* dst;
  int w, h, ip, op;
  size_t cut;
  int byte;
  int tensor;
};
__device__ float sample(const Params& p, float x, float y, int c) {
  x = fminf(fmaxf(x, 0.f), p.w - 1.f);
  y = fminf(fmaxf(y, 0.f), p.h - 1.f);
  int ax = (int)x, ay = (int)y, bx = min(ax + 1, p.w - 1), by = min(ay + 1, p.h - 1);
  auto read = [&](int i, int j) {
    const auto* row = p.src + j * p.ip;
    if (p.byte) return row[2 * i + c] / 255.f;
    return __half2float(((const half*)row)[2 * i + c]);
  };
  float a = read(ax, ay), b = read(bx, ay), d = read(ax, by), e = read(bx, by);
  return (a + (b - a) * (x - ax)) * (1 - (y - ay)) + (d + (e - d) * (x - ax)) * (y - ay);
}
__device__ float score(const Params& p, float x, float y, float dx, float dy, float s, int c) {
  float v = 0;
  for (int j = -2; j <= 2; j++)
    for (int i = -2; i <= 2; i++) {
      float d = sample(p, x + i * s, y + j * s, c) - sample(p, x + i * s + dx, y + j * s + dy, 1 - c);
      v = fmaf(d, d, v);
    }
  return sqrtf(v * 25);
}
__device__ float len(float x, float y) { return sqrtf(x * x + y * y); }
__device__ void refine(const Params& p, float x, float y, float s, int c, float& dx, float& dy, float& best) {
  float xx = dx, yy = dy;
  for (int i = -1; i <= 1; i++)
    for (int j = -1; j <= 1; j++) {
      if (!i && !j) continue;
      float a = xx + .5f * i, b = yy + .5f * j;
      float q = score(p, x, y, a, b, s, c) + .003f * len(a, b);
      if (q < best) {
        best = q;
        dx = a;
        dy = b;
      }
    }
}
__global__ void coarse(Params p) {
  const int gx = blockIdx.x, gy = blockIdx.y, lane = threadIdx.x;
  const float x = fminf(gx * 4.f + 1.5f, p.w - 1.f), y = fminf(gy * 4.f + 1.5f, p.h - 1.f);
  const float s = max(p.w, p.h) > 100 ? 1.85f : 1.5f;
  if (__half2float(*(const half*)(p.src + p.cut)) != 0) {
    if (!lane) {
      half* o = (half*)(p.dst + gy * p.op) + gx * 4;
      for (int i = 0; i < 4; i++) o[i] = __float2half(30000.f);
    }
    return;
  }
  __shared__ __align__(32) half A[16 * 32], B[16 * 32];
  __shared__ __align__(32) float D[16 * 16], norm[16], scores[96];
  float4 out = make_float4(0, 0, 0, 0);
  for (int c = 0; c < 2; c++) {
    if (!p.tensor) {
      // Direct CUDA control uses the same rounded samples but avoids matrix packing.
      float ref[25];
      for (int k = 0; k < 25; k++)
        ref[k] = __half2float(__float2half(sample(p, x + (k % 5 - 2) * s, y + (k / 5 - 2) * s, c)));
      for (int i = lane; i < 81; i += 32) {
        float sum = 0;
        for (int k = 0; k < 25; k++) {
          float b = __half2float(
              __float2half(sample(p, x + (k % 5 - 2) * s + i % 9 - 4, y + (k / 5 - 2) * s + i / 9 - 4, 1 - c)));
          float d = ref[k] - b;
          sum = fmaf(d, d, sum);
        }
        scores[i] = sqrtf(sum * 25.f);
      }
      __syncwarp();
    } else {
      // Independent spatial cells have independent candidate sets. Compute one row per warp, leaving unused
      // cross-products explicit.
      float normA = 0;
      for (int i = lane; i < 16 * 32; i += 32) {
        float v = 0;
        if (i < 25) v = sample(p, x + (i % 5 - 2) * s, y + (i / 5 - 2) * s, c);
        A[i] = __float2half(v);
      }
      __syncwarp();
      for (int k = 0; k < 25; k++) {
        float v = __half2float(A[k]);
        normA = fmaf(v, v, normA);
      }
      for (int base = 0; base < 81; base += 16) {
        for (int z = lane; z < 16 * 32; z += 32) {
          int idx = base + z / 32, t = z % 32;
          float v = 0;
          if (t < 25 && idx < 81)
            v = sample(p, x + (t % 5 - 2) * s + idx % 9 - 4, y + (t / 5 - 2) * s + idx / 9 - 4, 1 - c);
          B[z] = __float2half(v);
        }
        __syncwarp();
        if (lane < 16) {
          float n = 0;
          for (int k = 0; k < 25; k++) {
            float v = __half2float(B[lane * 32 + k]);
            n = fmaf(v, v, n);
          }
          norm[lane] = n;
        }
        wmma::fragment<wmma::matrix_a, 16, 16, 16, half, wmma::row_major> a;
        wmma::fragment<wmma::matrix_b, 16, 16, 16, half, wmma::col_major> b;
        wmma::fragment<wmma::accumulator, 16, 16, 16, float> d;
        wmma::fill_fragment(d, 0.f);
        for (int k = 0; k < 32; k += 16) {
          wmma::load_matrix_sync(a, A + k, 32);
          wmma::load_matrix_sync(b, B + k, 32);
          wmma::mma_sync(d, a, b, d);
        }
        wmma::store_matrix_sync(D, d, 16, wmma::mem_row_major);
        __syncwarp();
        if (lane < 16 && base + lane < 81)
          scores[base + lane] = sqrtf(fmaxf(0, normA + norm[lane] - 2 * D[lane]) * 25.f);
        __syncwarp();
      }
    }
    if (!lane) {
      float stat = score(p, x, y, 0, 0, s, c);
      float best = stat, inner = stat, dx = 0, dy = 0, ix = 0, iy = 0;
      if (stat != 0)
        for (int i = 0; i < 81; i++) {
          float a = i % 9 - 4, b = i / 9 - 4, q = scores[i] + .003f * len(a, b);
          if (q < inner && max(abs((int)a), abs((int)b)) <= 2) {
            inner = q;
            ix = a;
            iy = b;
          }
          if (q < best) {
            best = q;
            dx = a;
            dy = b;
          }
        }
      if (stat >= 1 && (ix != 0 || iy != 0) && len(dx - ix, dy - iy) >= 4) {
        refine(p, x, y, s, c, ix, iy, inner);
        if (inner < .5 && inner < best + .08f * (len(dx, dy) - len(ix, iy))) {
          best = inner;
          dx = ix;
          dy = iy;
        }
      }
      if (best > 1) refine(p, x, y, s, c, dx, dy, best);
      if (c == 0) {
        out.x = dx;
        out.y = dy;
      } else {
        out.z = dx;
        out.w = dy;
      }
    }
    __syncwarp();
  }
  if (!lane) {
    half* o = (half*)(p.dst + gy * p.op) + gx * 4;
    o[0] = __float2half(out.x);
    o[1] = __float2half(out.y);
    o[2] = __float2half(out.z);
    o[3] = __float2half(out.w);
  }
}
extern "C" cudaError_t runCoarse(const unsigned char* src, unsigned char* dst, int w, int h, int ip, int op, size_t cut,
                                 int byte, int tensor, cudaStream_t stream) {
  coarse<<<dim3((w + 3) / 4, (h + 3) / 4), 32, 0, stream>>>(Params{src, dst, w, h, ip, op, cut, byte, tensor});
  return cudaGetLastError();
}
