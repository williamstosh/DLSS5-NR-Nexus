/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Adapted from MFG Unlocker live_d3d11.cpp, CopySquares, WatchVertical,
// ReadVertical and CompareOffsets. Copyright (c) 2026 Michael Robles.
// See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

#include "../third_party/mfg-unlocker/source/native/scene_feed/dunia_policy.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "scene_inputs_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11::internal {

namespace dunia = ::scene_feed::dunia_policy;

// Use the observer's t2/t3 and b0 snapshots. A fourth texture is only
// needed to learn the vertical component, never to recognize the M pair.
class DuniaPhase {
  static constexpr uint32_t COLUMNS = 6, ROWS = 4, EDGE = dunia::kShiftSquare, ROAM = 16;
  struct Sample {
    ComPtr<ID3D11Texture2D> now, before;
    uint64_t frame = 0;
    float step = 0.f;
  };
  std::array<Sample, 4> samples_;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  uint64_t picture_ = 0, next_frame_ = 0;
  uint32_t taken_ = 0;
  dunia::OffsetTurns turns_;
  dunia::VerticalOffset vertical_;

  bool Copy(ID3D11DeviceContext* context, ComPtr<ID3D11Texture2D>& target, ID3D11Texture2D* source,
            uint32_t width, uint32_t height) noexcept {
    if (!target) {
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      const D3D11_TEXTURE2D_DESC desc{.Width = COLUMNS * EDGE, .Height = ROWS * EDGE, .MipLevels = 1, .ArraySize = 1,
          .Format = format_, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &target))) return false;
    }
    for (uint32_t row = 0; row < ROWS; ++row) {
      for (uint32_t column = 0; column < COLUMNS; ++column) {
        const UINT x = (2 * column + 1) * width / (2 * COLUMNS) - EDGE / 2 + taken_ * 7 % ROAM;
        const UINT y = (2 * row + 1) * height / (2 * ROWS) - EDGE / 2 + taken_ * 5 % ROAM;
        const D3D11_BOX box{x, y, 0, x + EDGE, y + EDGE, 1};
        context->CopySubresourceRegion(target.Get(), 0, column * EDGE, row * EDGE, 0, source, 0, &box);
      }
    }
    return true;
  }

  void Read(ID3D11DeviceContext* context) noexcept {
    while (!vertical_.Known()) {
      Sample* oldest = nullptr;
      for (auto& sample : samples_) {
        if (sample.frame && (!oldest || sample.frame < oldest->frame)) oldest = &sample;
      }
      if (!oldest) return;
      D3D11_MAPPED_SUBRESOURCE maps[2]{};
      // "before" was copied last. Poll it first, never wait on the GPU.
      auto hr = context->Map(oldest->before.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &maps[1]);
      if (SUCCEEDED(hr)) {
        hr = context->Map(oldest->now.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &maps[0]);
        if (SUCCEEDED(hr)) {
          for (uint32_t square = 0; square < COLUMNS * ROWS; ++square) {
            float lumas[2][EDGE * EDGE];
            for (uint32_t which = 0; which < 2; ++which) {
              for (uint32_t y = 0; y < EDGE; ++y) {
                const auto* row = static_cast<const uint8_t*>(maps[which].pData)
                    + size_t(square / COLUMNS * EDGE + y) * maps[which].RowPitch + size_t(square % COLUMNS) * EDGE * 4;
                for (uint32_t x = 0; x < EDGE; ++x) {
                  lumas[which][y * EDGE + x] = 0.25f * float(row[x * 4] + row[x * 4 + 2]) + 0.5f * float(row[x * 4 + 1]);
                }
              }
            }
            vertical_.Add(dunia::MeasureShift(lumas[0], lumas[1]), oldest->step);
          }
          context->Unmap(oldest->now.Get(), 0);
        }
        context->Unmap(oldest->before.Get(), 0);
      }
      if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
      oldest->frame = 0;
    }
    samples_ = {};
  }

  void Watch(ID3D11DeviceContext* context, const Pass& pass, const Resources& resources, float step) noexcept {
    const auto sequence = pass.frame.sequence;
    const auto picture = pass.graph.color;
    const auto last = std::exchange(picture_, pass.inputs[picture].id);
    if (!context || vertical_.Known()) return;
    Read(context);
    if (vertical_.Known() || sequence < next_frame_ || !last || std::abs(step) <= dunia::VerticalOffset::kStep) return;
    auto* now = resources.inputs[picture].Get();
    ID3D11Texture2D* before = nullptr;
    for (uint32_t i = 0; i < pass.input_count; ++i) {
      const auto& previous = pass.inputs[i];
      if (previous.slot == 3 && !previous.mip && previous.id == last) before = resources.inputs[i].Get();
    }
    if (!now || !before) return;
    D3D11_TEXTURE2D_DESC desc{}, other{};
    now->GetDesc(&desc);
    before->GetDesc(&other);
    using ::scene_feed::live_policy::CopyGroup;
    const auto family = CopyGroup(desc.Format);
    if ((family != DXGI_FORMAT_R8G8B8A8_TYPELESS && family != DXGI_FORMAT_B8G8R8A8_TYPELESS)
        || family != CopyGroup(other.Format) || other.Width != desc.Width || other.Height != desc.Height
        || desc.SampleDesc.Count != 1 || other.SampleDesc.Count != 1
        || desc.Width < COLUMNS * (EDGE + 2 * ROAM) || desc.Height < ROWS * (EDGE + 2 * ROAM)) return;
    if (format_ != family) {
      samples_ = {};
      format_ = family;
    }
    for (auto& sample : samples_) {
      if (sample.frame) continue;
      ComPtr<ID3D11Predicate> predicate;
      BOOL condition = FALSE;
      context->GetPredication(&predicate, &condition);
      if (predicate) context->SetPredication(nullptr, FALSE);
      const bool copied = Copy(context, sample.now, now, desc.Width, desc.Height)
          && Copy(context, sample.before, before, desc.Width, desc.Height);
      if (predicate) context->SetPredication(predicate.Get(), condition);
      if (copied) {
        sample.frame = sequence;
        sample.step = step;
        next_frame_ = sequence + (++taken_ < 1200 ? 3 : 31);
      }
      return;
    }
  }

 public:
  bool Observe(ID3D11DeviceContext* context, const Pass& pass, const Resources& resources, uint32_t available,
               float& x, float& y, float& previous_x, float& previous_y) noexcept {
    const auto sequence = pass.frame.sequence;
    std::array<float, 23> constants;
    if (available >= constants.size()) {
      std::memcpy(constants.data(), resources.globals.data(), sizeof(constants));
      float told = 0.f;
      if (dunia::SampleOffset(constants.data(), told)) turns_.Note(sequence, told, 0.f, true);
    }
    const bool pair = turns_.Of(sequence, x, y) && turns_.Of(sequence - 1, previous_x, previous_y);
    Watch(context, pass, resources, pair ? x - previous_x : 0.f);
    if (!pair) return false;
    x = -x;
    previous_x = -previous_x;
    y = vertical_.Of(x);
    previous_y = vertical_.Of(previous_x);
    return true;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11::internal
