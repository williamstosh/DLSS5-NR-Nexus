/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <dxgi1_6.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "source_frame.hpp"

namespace nr::test::source {

enum class Signal { SDR8, SDR10, HDR10, SCRGB };

inline const char* Encoding(Signal signal, bool rgba) {
  switch (signal) {
    case Signal::SDR10: return "G22 BT.709 D65 R10G10B10A2";
    case Signal::HDR10: return "PQ ST2084 BT.2020 D65 R10G10B10A2";
    case Signal::SCRGB: return "scRGB linear BT.709 D65 RGBA16F";
    default: return rgba ? "sRGB BT.709 D65 RGBA8" : "sRGB BT.709 D65 BGRA8";
  }
}

inline DXGI_FORMAT BufferFormat(Signal signal, bool rgba = false) {
  if (signal == Signal::SCRGB) return DXGI_FORMAT_R16G16B16A16_FLOAT;
  if (signal != Signal::SDR8) return DXGI_FORMAT_R10G10B10A2_UNORM;
  return rgba ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
}

inline DXGI_COLOR_SPACE_TYPE BufferSpace(Signal signal) {
  if (signal == Signal::HDR10) return DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  if (signal == Signal::SCRGB) return DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  return DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
}

// Native, full-range signal samples. There is no 8-bit intermediate for the
// ramp, patches or animation. RGB primaries are authored in the declared gamut.
class SignalPattern {
 public:
  explicit SignalPattern(Signal signal) : signal_(signal), bytes_(signal == Signal::SCRGB ? 8U : 4U) {}

  uint32_t Bytes() const { return bytes_; }

  static constexpr std::array<double, 11> HDR_NITS{0, .005, .1, 1, 10, 80, 100, 203, 400, 600, 1000};
  static constexpr std::array<double, 11> SDR_NITS{0, .005, .1, 1, 5, 10, 18, 25, 50, 75, 100};

  static uint32_t Code(Signal signal, double nits) {
    if (signal == Signal::SCRGB) {
      return DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(nits / 80.0));
    }
    if (signal == Signal::SDR10) return static_cast<uint32_t>(std::lround(1023.0 * std::pow(nits / 100.0, 1.0 / 2.2)));
    const auto p = std::pow(nits / 10000.0, 2610.0 / 16384.0);
    const auto pq = std::pow((3424.0 / 4096.0 + 2413.0 / 128.0 * p) / (1.0 + 2392.0 / 128.0 * p), 2523.0 / 32.0);
    return static_cast<uint32_t>(std::lround(pq * 1023.0));
  }

  void Resize(uint32_t width) {
    if (signal_ == Signal::SDR8) return;
    const auto& patches = signal_ == Signal::SDR10 ? SDR_NITS : HDR_NITS;
    const double paper = signal_ == Signal::SDR10 ? 100.0 : 203.0;
    const auto white = Code(signal_, paper);
    black_ = Pack(0, 0, 0);
    white_ = Pack(white, white, white);
    corners_ = {Pack(white, 0, 0), Pack(0, white, 0), Pack(0, 0, white), Pack(white, white, 0)};
    std::array<uint32_t, 256> values{};
    for (uint32_t i = 0; i < values.size(); ++i) {
      values[i] = Code(signal_, paper * i / 255.0);
    }
    tile_.resize(TILE * TILE * bytes_);
    for (uint32_t y = 0; y < TILE; ++y) {
      for (uint32_t x = 0; x < TILE; ++x) {
        const auto checker = ((x ^ y) & 32U) * 2U;
        const auto pixel = Pack(values[16 + ((x ^ (y / 3)) & 127) + checker],
                                values[16 + ((x / 4 + y / 2) & 127) + checker],
                                values[32 + ((x + y) & 127) + checker]);
        std::memcpy(tile_.data() + (y * TILE + x) * bytes_, &pixel, bytes_);
      }
    }
    std::array<uint64_t, HDR_NITS.size()> colors{};
    for (size_t i = 0; i < colors.size(); ++i) {
      const auto value = Code(signal_, patches[i]);
      colors[i] = Pack(value, value, value);
    }
    steps_.resize(width * bytes_);
    ramp_.resize(width * bytes_);
    for (uint32_t x = 0; x < width; ++x) {
      const auto& patch = colors[x * colors.size() / width];
      std::memcpy(steps_.data() + x * bytes_, &patch, bytes_);
      // Use every available integer code through the selected peak. scRGB
      // instead ramps from -0.125 to 12.5, testing signed and >1 values.
      const auto t = static_cast<double>(x) / (width - 1);
      const auto level = signal_ == Signal::SCRGB
          ? Code(signal_, -10.0 + t * 1010.0)
          : static_cast<uint32_t>(std::lround(t * Code(signal_, patches.back())));
      const auto pixel = Pack(level, level, level);
      std::memcpy(ramp_.data() + x * bytes_, &pixel, bytes_);
    }
  }

  void Draw(const Pattern& original, void* data, uint32_t pitch, Size size, uint32_t frame, bool still) const {
    if (signal_ == Signal::SDR8) {
      original.Draw(data, pitch, size, frame, still);
      return;
    }
    Check(data && size.width >= 320 && size.height >= 128 && pitch >= size.width * bytes_
              && steps_.size() == size.width * bytes_, "invalid signal dimensions");
    const auto pan = still ? 0U : frame;
    for (uint32_t y = 0; y < size.height; ++y) {
      auto* row = static_cast<uint8_t*>(data) + static_cast<size_t>(y) * pitch;
      if (y >= size.height * 3 / 8 && y < size.height * 5 / 8) {
        const auto& strip = (y < size.height / 2 ? steps_ : ramp_);
        std::memcpy(row, strip.data(), strip.size());
        continue;
      }
      for (uint32_t x = 0; x < size.width;) {
        const auto offset = (x + pan) % TILE;
        const auto count = std::min(size.width - x, TILE - offset);
        std::memcpy(row + x * bytes_, tile_.data() + (y % TILE * TILE + offset) * bytes_, count * bytes_);
        x += count;
      }
      const auto fill = [&](uint32_t x, uint32_t count, uint64_t pixel) {
        for (uint32_t i = 0; i < count; ++i) std::memcpy(row + (x + i) * bytes_, &pixel, bytes_);
      };
      if (y < 32 || y >= size.height - 32) {
        const auto index = (y < 32 ? 0 : 2);
        fill(0, 32, corners_[index]);
        fill(size.width - 32, 32, corners_[index + 1]);
      }
      if (y >= 8 && y < 24) {
        for (uint32_t bit = 0; bit < 24; ++bit) fill(40 + bit * 8, 8, ((frame >> bit) & 1) ? white_ : black_);
      }
    }
  }

 private:
  uint64_t Pack(uint64_t r, uint64_t g, uint64_t b) const {
    if (signal_ == Signal::SCRGB) return r | (g << 16) | (b << 32) | (uint64_t{0x3c00} << 48);
    return r | (g << 10) | (b << 20) | (uint64_t{3} << 30);
  }

  static constexpr uint32_t TILE = 256;
  Signal signal_;
  uint32_t bytes_;
  uint64_t black_ = 0;
  uint64_t white_ = 0;
  std::array<uint64_t, 4> corners_{};
  std::vector<uint8_t> tile_, steps_, ramp_;
};

enum class MetadataStage { INITIAL, CHANGE, CLEAR };

struct MetadataSchedule {
  bool disabled = false;
  uint32_t change = UINT32_MAX;
  uint32_t clear = UINT32_MAX;

  MetadataStage Stage(uint32_t frame) const {
    if (frame >= clear) return MetadataStage::CLEAR;
    if (frame >= change) return MetadataStage::CHANGE;
    return MetadataStage::INITIAL;
  }

  static DXGI_HDR_METADATA_HDR10 Payload(MetadataStage stage) {
    if (stage == MetadataStage::CLEAR) return {};
    const bool changed = stage == MetadataStage::CHANGE;
    return {.RedPrimary = {35400, 14600}, .GreenPrimary = {8500, 39850}, .BluePrimary = {6550, 2300},
            .WhitePoint = {15635, 16450}, .MaxMasteringLuminance = changed ? 4000U : 1000U,
            .MinMasteringLuminance = changed ? 50U : 1U, .MaxContentLightLevel = 1000, .MaxFrameAverageLightLevel = 400};
  }
};

inline int64_t Qpc() {
  LARGE_INTEGER value{};
  QueryPerformanceCounter(&value);
  return value.QuadPart;
}

class DxgiRenderer : public Renderer {
 public:
  DxgiRenderer(Vsync sync, Signal signal) : Renderer(sync), signal_(signal), image_(signal) {}

  DXGI_SWAP_CHAIN_DESC Description(Size size) const {
    DXGI_SWAP_CHAIN_DESC actual{};
    CheckHr(Chain()->GetDesc(&actual), "GetDesc(swap chain)");
    Check(actual.BufferDesc.Width == size.width && actual.BufferDesc.Height == size.height, "unexpected DXGI buffer size");
    if (signal_ != Signal::SDR8) {
      Check(actual.BufferDesc.Format == BufferFormat(signal_), "unexpected DXGI signal format");
    }
    return actual;
  }

  void Configure(Size size, const MetadataSchedule& schedule, uint32_t frame, bool new_buffers) {
    if (signal_ == Signal::SDR8) return;
    const auto desc = Description(size);
    const auto hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(desc.OutputWindow));
    if (new_buffers) {
      Microsoft::WRL::ComPtr<IDXGISwapChain3> control;
      const auto space = BufferSpace(signal_);
      UINT flags = 0;
      const auto query = Chain()->QueryInterface(IID_PPV_ARGS(&control));
      const auto support = SUCCEEDED(query) ? control->CheckColorSpaceSupport(space, &flags) : query;
      const bool can_set = SUCCEEDED(support) && (flags & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT);
      const auto before = Qpc();
      const auto set = can_set ? control->SetColorSpace1(space) : DXGI_ERROR_UNSUPPORTED;
      const auto after = Qpc();
      std::printf("{\"event\":\"signal\",\"frame\":%u,\"hwnd\":%llu,\"qpc\":%lld,\"return_qpc\":%lld,"
                  "\"format\":%u,\"color\":%u,\"swap_effect\":%u,\"query_hr\":%ld,\"support_flags\":%u,\"support_hr\":",
                  frame, hwnd, before, after, static_cast<unsigned>(desc.BufferDesc.Format), static_cast<unsigned>(space),
                  static_cast<unsigned>(desc.SwapEffect), query, flags);
      if (SUCCEEDED(query)) std::printf("%ld", support);
      else std::printf("null");
      std::printf(",\"set_hr\":");
      if (can_set) std::printf("%ld", set);
      else std::printf("null");
      std::puts("}");
      std::fflush(stdout);
      CheckHr(support, "CheckColorSpaceSupport");
      Check(can_set, "DXGI signal lacks PRESENT support");
      CheckHr(set, "SetColorSpace1");
      Check(set == S_OK, "SetColorSpace1 returned a non-S_OK status");
    }
    if (signal_ != Signal::HDR10 || schedule.disabled) return;
    const auto stage = schedule.Stage(frame);
    const auto* label = stage == MetadataStage::CLEAR ? "clear" : (stage == MetadataStage::CHANGE ? "change" : "initial");
    auto payload = MetadataSchedule::Payload(stage);
    const auto type = stage == MetadataStage::CLEAR ? DXGI_HDR_METADATA_TYPE_NONE : DXGI_HDR_METADATA_TYPE_HDR10;
    const UINT bytes = stage == MetadataStage::CLEAR ? 0U : sizeof(payload);
    Microsoft::WRL::ComPtr<IDXGISwapChain4> control;
    const auto query = Chain()->QueryInterface(IID_PPV_ARGS(&control));
    const auto before = Qpc();
    const auto set = SUCCEEDED(query) ? control->SetHDRMetaData(type, bytes, bytes ? &payload : nullptr) : query;
    const auto after = Qpc();
    std::printf("{\"event\":\"metadata\",\"stage\":\"%s\",\"frame\":%u,\"hwnd\":%llu,\"qpc\":%lld,\"return_qpc\":%lld,"
                "\"new_buffers\":%u,\"type\":%u,\"bytes\":%u,\"query_hr\":%ld,\"hr\":",
                label, frame, hwnd, before, after, static_cast<unsigned>(new_buffers), static_cast<unsigned>(type), bytes, query);
    if (SUCCEEDED(query)) std::printf("%ld", set);
    else std::printf("null");
    if (bytes) {
      std::printf(",\"red\":[%u,%u],\"green\":[%u,%u],\"blue\":[%u,%u],\"white\":[%u,%u],"
                  "\"mastering_max_nits\":%u,\"mastering_min_0001_nits\":%u,\"max_cll\":%u,\"max_fall\":%u",
                  payload.RedPrimary[0], payload.RedPrimary[1], payload.GreenPrimary[0], payload.GreenPrimary[1],
                  payload.BluePrimary[0], payload.BluePrimary[1], payload.WhitePoint[0], payload.WhitePoint[1],
                  payload.MaxMasteringLuminance, payload.MinMasteringLuminance, payload.MaxContentLightLevel,
                  payload.MaxFrameAverageLightLevel);
    }
    std::puts("}");
    std::fflush(stdout);
    CheckHr(query, "IDXGISwapChain4");
    CheckHr(set, "SetHDRMetaData");
    Check(set == S_OK, "SetHDRMetaData returned a non-S_OK status");
  }

 protected:
  virtual IDXGISwapChain* Chain() const = 0;
  Signal signal_;
  SignalPattern image_;
};

}  // namespace nr::test::source
