/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <reshade.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "host_shutdown.hpp"

namespace renodx::addons::dlss5::bridge::depth11 {
enum class CapturePoint { NONE, BEFORE_CLEAR, PRESENT, PLANE_ONLY };

struct Frame {
  uint64_t hwnd = 0, generation = 0, sequence = 0, ordinal = 0, birth = 0;
  uint32_t width = 0, height = 0;
  CapturePoint point = CapturePoint::NONE;

  bool SameSource(const Frame& other) const {
    return hwnd == other.hwnd && generation == other.generation && birth == other.birth
        && width == other.width && height == other.height && point == other.point;
  }
  bool Matches(const Frame& other, bool posted) const {
    return posted && point != CapturePoint::NONE && SameSource(other)
        && ordinal == other.ordinal && sequence == other.sequence;
  }
};

struct Markers {
  uint32_t writes = 0, compare = 0, opening = 0, closing = 0;
  Raster last_write, at_clear;
};

namespace internal {
// The two observed single-sample DSVs are R24G8_TYPELESS. Only the low
// 24 bits are depth. No color, stencil or per-position data is logged.
struct Grid {
  static constexpr uint32_t COLS = 16, ROWS = 9, MAX_BYTES = 32 * 1024 * 1024, ONE = 0xffffff;
  std::array<uint32_t, COLS * ROWS> depth{};
  uint32_t low = ONE, high = 0, zero = 0, one = 0, changed = 0;

  static bool Fits(uint32_t width, uint32_t height) {
    return width >= COLS && height >= ROWS && static_cast<uint64_t>(width) * height <= MAX_BYTES / 4;
  }

  // CopyResource returns void. Prime this staging texture at the read
  // positions so a rejected copy cannot pass by returning a previous frame.
  bool Access(const D3D11_MAPPED_SUBRESOURCE& data, const Frame& frame, bool prime, const Grid* prior = nullptr) {
    if (!data.pData || !Fits(frame.width, frame.height) || data.RowPitch < frame.width * 4
        || data.RowPitch % 4 || static_cast<uint64_t>(data.RowPitch) * frame.height > MAX_BYTES) return false;
    for (uint32_t j = 0; j < ROWS; ++j) {
      const auto y = (2 * j + 1) * frame.height / (2 * ROWS);
      auto* row = static_cast<uint32_t*>(data.pData) + y * (data.RowPitch / 4);
      for (uint32_t i = 0; i < COLS; ++i) {
        const auto x = (2 * i + 1) * frame.width / (2 * COLS);
        const auto k = j * COLS + i;
        const auto marker = 0xac51000du ^ (static_cast<uint32_t>(frame.ordinal) + k * 0x10101u);
        if (prime) {
          row[x] = marker;
          continue;
        }
        const uint32_t raw = row[x];
        if (raw == marker) return false;
        const auto z = depth[k] = raw & ONE;
        if (z < low) low = z;
        if (z > high) high = z;
        zero += z == 0;
        one += z == ONE;
        changed += prior && z != prior->depth[k];
      }
    }
    return true;
  }
};

// All native calls occur on the selected immediate context's original
// Present thread, outside the observer mutex. Only one slot per process.
class Probe {
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;
  ComPtr<ID3D11Texture2D> staging_, source_;
  ComPtr<ID3D11Query> query_;
  Frame frame_, prior_, sampled_plane_;
  Grid previous_;
  Markers marks_;
  D3D11_VIEWPORT native_view_{};
  UINT native_count_ = 0;
  // Switching devices, chains or presenter threads also retires the slot.
  // It must not reset the process-wide allocation/copy rate limit.
  inline static std::atomic<uint64_t> next_ = 0;
  uint64_t start_ = 0;
  LARGE_INTEGER copied_{};
  bool armed_ = false, pending_ = false;
  const char* reason_ = nullptr;
  HRESULT result_ = S_OK;

  void Report(const char* reason, const Grid* grid = nullptr) const {
    LARGE_INTEGER observed{};
    QueryPerformanceCounter(&observed);
    char line[1280]{};
    std::snprintf(line, sizeof(line),
        "NR-BRIDGE depth11_gpu evidence=%s reason=%s hr=%08lx point=%s source_hwnd=%llu generation=%llu "
        "sequence=%llu ordinal=%llu resource_generation=%llu size=%ux%u format=44 writes=%u compare_bits=%u "
        "opening_bits=%u closing_bits=%u copy_qpc=%lld observed_qpc=%lld gpu_proven=%u convention_known=0 "
        "plane_only=%u consumer_eligible=0",
        grid ? "gpu_readback" : "unavailable", reason, result_,
        frame_.point == CapturePoint::PRESENT ? "at_present" : "before_clear", frame_.hwnd, frame_.generation,
        frame_.sequence, frame_.ordinal, frame_.birth, frame_.width, frame_.height, marks_.writes, marks_.compare,
        marks_.opening, marks_.closing, copied_.QuadPart, observed.QuadPart, grid ? 1u : 0u,
        frame_.point == CapturePoint::PLANE_ONLY ? 1u : 0u);
    if (grid) {
      const auto len = std::strlen(line);
      std::snprintf(line + len, sizeof(line) - len,
          " samples=%zu z24_min=%u z24_max=%u zero=%u one=%u interior=%zu prior_sequence=%llu changed=%u",
          grid->depth.size(), grid->low, grid->high, grid->zero, grid->one,
          grid->depth.size() - grid->zero - grid->one, frame_.SameSource(prior_) ? prior_.sequence : 0, grid->changed);
      if (frame_.point != CapturePoint::PRESENT) {
        const auto pos = std::strlen(line);
        const auto& write = marks_.last_write.area;
        const auto& clear = marks_.at_clear.area;
        std::snprintf(line + pos, sizeof(line) - pos,
            " write_count=%u write_vp=%.7g,%.7g,%.7g,%.7g,%.7g,%.7g "
            "clear_count=%u clear_vp=%.7g,%.7g,%.7g,%.7g,%.7g,%.7g "
            "rs_count=%u rs_at_clear=%.7g,%.7g,%.7g,%.7g,%.7g,%.7g",
            marks_.last_write.count, write.x, write.y, write.width, write.height, write.min_depth, write.max_depth,
            marks_.at_clear.count, clear.x, clear.y, clear.width, clear.height, clear.min_depth, clear.max_depth,
            native_count_, native_view_.TopLeftX, native_view_.TopLeftY, native_view_.Width, native_view_.Height,
            native_view_.MinDepth, native_view_.MaxDepth);
      }
    }
    reshade::log::message(reshade::log::level::info, line);
  }

  const char* Prepare(ID3D11DeviceContext* context) {
    if (!Grid::Fits(frame_.width, frame_.height)) return "extent_limit";
    if (!staging_ || !query_) {
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      if (!device || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_10_1) return "feature_level";
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = frame_.width;
      desc.Height = frame_.height;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
      desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
      if (FAILED(result_ = device->CreateTexture2D(&desc, nullptr, &staging_))) return "staging";
      const D3D11_QUERY_DESC event{D3D11_QUERY_EVENT, 0};
      if (FAILED(result_ = device->CreateQuery(&event, &query_))) return "query";
    }
    D3D11_MAPPED_SUBRESOURCE data{};
    result_ = context->Map(staging_.Get(), 0, D3D11_MAP_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, &data);
    if (FAILED(result_)) return "prime";
    const bool primed = Grid{}.Access(data, frame_, true);
    context->Unmap(staging_.Get(), 0);
    return primed ? nullptr : "pitch_limit";
  }

  void Copy(ID3D11DeviceContext* context) {
    ComPtr<ID3D11Predicate> predicate;
    BOOL value = FALSE;
    context->GetPredication(&predicate, &value);
    if (predicate) {
      reason_ = "predicated";
      return;
    }
    if (frame_.point != CapturePoint::PRESENT) {
      // This checks the state at Clear, not the viewport of any earlier draw.
      D3D11_VIEWPORT views[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
      native_count_ = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
      context->RSGetViewports(&native_count_, views);
      native_view_ = views[0];
    }
    // DX11 depth must be copied as a complete subresource. Do not bind,
    // unbind, resolve, change predication or flush the game's context.
    QueryPerformanceCounter(&copied_);
    context->CopyResource(staging_.Get(), source_.Get());
    context->End(query_.Get());
    pending_ = true;
  }

  void Reset() {
    staging_.Reset();
    query_.Reset();
    source_.Reset();
    pending_ = armed_ = false;
  }

  void Poll(ID3D11DeviceContext* context, uint64_t now) {
    if (now - start_ > 5000) {
      Report("timeout");
      Reset();
      return;
    }
    BOOL complete = FALSE;
    result_ = context->GetData(query_.Get(), &complete, sizeof(complete), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (result_ == S_FALSE || (result_ == S_OK && !complete)) return;
    if (FAILED(result_)) {
      Report("get_data");
      Reset();
      return;
    }
    D3D11_MAPPED_SUBRESOURCE data{};
    result_ = context->Map(staging_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &data);
    if (result_ == DXGI_ERROR_WAS_STILL_DRAWING) return;
    if (FAILED(result_)) {
      Report("map");
      Reset();
      return;
    }
    Grid result;
    const bool valid = result.Access(data, frame_, false, frame_.SameSource(prior_) ? &previous_ : nullptr);
    context->Unmap(staging_.Get(), 0);
    pending_ = false;
    if (!valid) {
      Report("marker_or_pitch");
      return;
    }
    Report("sampled", &result);
    if (frame_.point == CapturePoint::PLANE_ONLY) sampled_plane_ = frame_;
    previous_ = result;
    prior_ = frame_;
  }

 public:
  reshade::api::command_list* const list;
  reshade::api::swapchain* const chain;
  const DWORD thread = GetCurrentThreadId();
  Probe(reshade::api::command_list* immediate, reshade::api::swapchain* swapchain) : list(immediate), chain(swapchain) {}
  ~Probe() {
    if (HostTerminating()) {
      staging_.Detach();
      query_.Detach();
      source_.Detach();
    }
  }

  uint64_t Wanted(uint64_t ordinal, bool before, bool written) const {
    if (!armed_ || pending_ || reason_ || source_ || frame_.ordinal != ordinal) return 0;
    if (frame_.point == CapturePoint::PLANE_ONLY) return written && !before ? frame_.birth : 0;
    return before || frame_.point == CapturePoint::PRESENT ? frame_.birth : 0;
  }

  // Never cast a cached integer back to an object. Borrow the view only
  // inside this event and prove that it references the expected resource.
  void Reference(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, uint64_t expected) {
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    if (reinterpret_cast<uintptr_t>(resource.Get()) != expected || FAILED(result_ = resource.As(&source_))) {
      reason_ = "resource";
      return;
    }
    D3D11_TEXTURE2D_DESC desc{};
    source_->GetDesc(&desc);
    if (desc.Width != frame_.width || desc.Height != frame_.height || desc.ArraySize != 1 || desc.MipLevels != 1
        || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality || desc.Format != DXGI_FORMAT_R24G8_TYPELESS
        || !(desc.BindFlags & D3D11_BIND_DEPTH_STENCIL)) {
      reason_ = "descriptor";
    } else if (frame_.point != CapturePoint::PRESENT) {
      Copy(context);
    }
    if (reason_ || pending_) source_.Reset();
  }

  void Seal(ID3D11DeviceContext* context, reshade::api::swapchain* swapchain, uint64_t ordinal) {
    if (!armed_) return;
    if (frame_.ordinal != ordinal || chain != swapchain) {
      Reset();
      return;
    }
    if (source_ && frame_.point == CapturePoint::PRESENT) Copy(context);
    source_.Reset();
  }

  void Associate(ID3D11DeviceContext* context, const Frame& actual, Markers marks, bool posted, uint64_t now) {
    if (armed_) {
      armed_ = false;
      if (!frame_.Matches(actual, posted)) {
        Report("unmatched");
        Reset();
      } else {
        marks_ = marks;
        if (!pending_) Report(reason_ ? reason_ : "no_view_event");
      }
      return;
    }
    if (pending_) {
      if (actual.hwnd != frame_.hwnd || actual.generation != frame_.generation) Reset();
      else Poll(context, now);
      return;
    }
    if (!posted || actual.point == CapturePoint::NONE) return;
    if (actual.point == CapturePoint::PLANE_ONLY && actual.SameSource(sampled_plane_)) return;
    auto due = next_.load(std::memory_order_relaxed);
    if (now < due || !next_.compare_exchange_strong(due, now + 2000, std::memory_order_relaxed)) return;
    if (actual.width != frame_.width || actual.height != frame_.height) Reset();
    // Predict a single capture, then require the actual frame and its final
    // CPU evidence to match before polling. A skipped frame cannot qualify.
    frame_ = actual;
    ++frame_.ordinal;
    ++frame_.sequence;
    start_ = now;
    copied_ = {};
    marks_ = {};
    result_ = S_OK;
    reason_ = Prepare(context);
    if (reason_) {
      Report(reason_);
      Reset();
    } else {
      armed_ = true;
    }
  }
};
}  // namespace internal
}  // namespace renodx::addons::dlss5::bridge::depth11

#endif
