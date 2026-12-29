/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <numeric>
#include <vector>

#include "../temporal/scene_audit_dx11.hpp"
#include "d3d12_test_gpu.hpp"

namespace motion_cost {
namespace dx11 = renodx::addons::dlss5::scene_feed::dx11;
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;

inline int64_t Now() {
  LARGE_INTEGER value{};
  Check(QueryPerformanceCounter(&value) != FALSE, "QPC");
  return value.QuadPart;
}

inline ComPtr<ID3D11Query> Query(ID3D11Device* device, D3D11_QUERY type) {
  ComPtr<ID3D11Query> query;
  const D3D11_QUERY_DESC desc{.Query = type};
  Check(SUCCEEDED(device->CreateQuery(&desc, &query)), "DX11 motion timing query");
  return query;
}

struct Sample {
  double gpu = 0., submit = 0., poll = 0.;
  UINT64 threads = 0;
};

struct Arm {
  dx11::MotionAudit audit;
  dx11::AuditedMotion result;
  ComPtr<ID3D11Query> start, end, pipeline;
  Sample sample;
  bool delivered = false;

  explicit Arm(ID3D11Device* device)
      : start(Query(device, D3D11_QUERY_TIMESTAMP)), end(Query(device, D3D11_QUERY_TIMESTAMP)),
        pipeline(Query(device, D3D11_QUERY_PIPELINE_STATISTICS)) {}
};

// As in scene_database_capture_cost_tests, QPC brackets submission and GPU
// timestamps bracket the recorded work. Submit both arms before waiting.
struct Timer {
  ID3D11DeviceContext* context;
  ComPtr<ID3D11Query> disjoint;
  double us;

  Timer(ID3D11Device* device, ID3D11DeviceContext* immediate)
      : context(immediate), disjoint(Query(device, D3D11_QUERY_TIMESTAMP_DISJOINT)) {
    LARGE_INTEGER frequency{};
    Check(QueryPerformanceFrequency(&frequency) != FALSE, "QPC frequency");
    us = 1.e6 / static_cast<double>(frequency.QuadPart);
  }

  void Measure(const dx11::Pass& pass, const dx11::Resources& resources, std::initializer_list<Arm*> arms) {
    context->Begin(disjoint.Get());
    for (auto* arm : arms) {
      arm->sample = {};
      context->Begin(arm->pipeline.Get());
      context->End(arm->start.Get());
      const auto start = Now();
      arm->delivered = arm->audit.Observe(context, pass, resources, &arm->result);
      arm->sample.submit = static_cast<double>(Now() - start) * us;
      context->End(arm->end.Get());
      context->End(arm->pipeline.Get());
    }
    context->End(disjoint.Get());
    context->Flush();
    const auto deadline = GetTickCount64() + 15000;
    const auto read = [&](ID3D11Query* query, auto& data) {
      for (;;) {
        const auto hr = context->GetData(query, &data, sizeof(data), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr == S_OK) return;
        Check(hr == S_FALSE && GetTickCount64() < deadline, "DX11 motion timing read failed or timed out");
        Sleep(1);
      }
    };
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT calibration{};
    read(disjoint.Get(), calibration);
    Check(!calibration.Disjoint && calibration.Frequency, "disjoint timestamps, no GPU result");
    for (auto* arm : arms) {
      UINT64 begin = 0, end = 0;
      D3D11_QUERY_DATA_PIPELINE_STATISTICS stats{};
      read(arm->start.Get(), begin);
      read(arm->end.Get(), end);
      read(arm->pipeline.Get(), stats);
      Check(end > begin, "invalid GPU timing interval");
      arm->sample.gpu = static_cast<double>(end - begin) * 1.e6 / static_cast<double>(calibration.Frequency);
      arm->sample.threads = stats.CSInvocations;
    }
  }
};

inline void Report(const char* label, std::vector<double> samples) {
  std::sort(samples.begin(), samples.end());
  const auto count = samples.size();
  const auto median = (samples[(count - 1) / 2] + samples[count / 2]) * .5;
  const auto mean = std::accumulate(samples.begin(), samples.end(), 0.) / static_cast<double>(count);
  std::printf("%s n=%zu mean_us=%.4f p50_us=%.4f p95_us=%.4f\n", label, count, mean, median,
              samples[(count * 95 + 99) / 100 - 1]);
}

// Full-plane readback deliberately runs outside the timestamp intervals.
template <typename T, typename Expected>
void CheckPlane(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* plane,
                UINT width, UINT height, Expected expected) {
  D3D11_TEXTURE2D_DESC desc{};
  plane->GetDesc(&desc);
  Check(desc.Width == width && desc.Height == height, "active DX11 output extent");
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.BindFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "motion plane staging");
  context->CopyResource(staging.Get(), plane);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "motion plane readback");
  size_t differences = 0;
  for (UINT y = 0; y < height; ++y) {
    const auto* row = reinterpret_cast<const T*>(static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch);
    for (UINT x = 0; x < width; ++x) differences += row[x] != expected(y * width + x);
  }
  context->Unmap(staging.Get(), 0);
  Check(!differences, sizeof(T) == 1 ? "motion mask mismatch" : "decoded motion mismatch");
}
}  // namespace motion_cost
