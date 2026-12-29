/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once
#include "layer_view.hpp"
#include <atomic>
#include <array>
#include <bit>
#include <functional>
#include <memory>
#include <mutex>
#include <deque>
#include <optional>
#include <chrono>

namespace renodx::addons::dlss5::ui::layer_view {

enum class Reader : uint32_t { NR, SR, FG };
enum class Api : uint32_t { DX11, DX12, VULKAN };
enum class Origin : uint8_t { UNKNOWN, GAME, DISCOVERED, RECONSTRUCTED, NVOF, AMD, PLANE, NEUTRAL };
struct Request {
  Reader consumer = Reader::NR;
  Mode mode = Mode::OFF;
  float opacity = 1.f;
  uint64_t generation = 0;
};
struct PlaneDetails {
  uintptr_t resource = 0;
  uint32_t format = 0;
  Plane region;
  Origin origin = Origin::UNKNOWN;
};
struct Details {
  Api api = Api::DX12;
  Reader consumer = Reader::NR;
  uintptr_t device = 0, context = 0, color = 0;
  uint64_t epoch = 0, sequence = 0, frame_serial = 0;
  int64_t observed_ns = 0;
  PlaneDetails motion, depth;
  float motion_scale_x = 0.f, motion_scale_y = 0.f;
  float jitter_x = 0.f, jitter_y = 0.f;
  bool jitter_known = false, reset = false, depth_direction_known = false, depth_near_one = false;
  bool camera_known = false;
  std::array<float, 16> camera{};
  uint32_t render_width = 0, render_height = 0, output_width = 0, output_height = 0;
  bool color_only = false; // consumer actually accepted color without M/D
  uint32_t nr_pass = 0; // one-based logical NR pass, zero if not applicable
};

// Control state is only in the add-on that owns the actual NR/SR/XeFG SDK
// call paths. No raw capture, scan or algorithm demand follows an OFF request.
inline constexpr uint64_t request_mask = (uint64_t{1} << 40) - 1u;
inline std::atomic_uint64_t request_word{(uint64_t{1} << 40) | (uint64_t{std::bit_cast<uint32_t>(1.f)} << 8)};
inline std::atomic_uint64_t serial{0};
inline std::atomic_bool details_wanted{false};

inline void SetRequest(Request request) noexcept {
  const float opacity = std::isfinite(request.opacity) ? std::clamp(request.opacity, 0.f, 1.f) : 1.f;
  const uint64_t word = (uint64_t{std::bit_cast<uint32_t>(opacity)} << 8)
      | (static_cast<uint64_t>(request.consumer) << 4) | static_cast<uint32_t>(request.mode);
  auto prior = request_word.load(std::memory_order_acquire);
  while ((prior & request_mask) != word) {
    const auto next = (((prior >> 40) + 1u) << 40) | word;
    if (request_word.compare_exchange_weak(prior, next, std::memory_order_acq_rel)) break;
  }
}
inline Request GetRequest() noexcept {
  const auto word = request_word.load(std::memory_order_acquire);
  return {.consumer = static_cast<Reader>((word >> 4) & 15u), .mode = static_cast<Mode>(word & 15u),
      .opacity = std::bit_cast<float>(static_cast<uint32_t>(word >> 8)),
      .generation = word >> 40};
}
inline bool Wanted(Reader consumer) noexcept {
  const auto request = GetRequest();
  return request.mode != Mode::OFF && request.consumer == consumer;
}
inline void SetDetailsWanted(bool value) noexcept { details_wanted.store(value, std::memory_order_relaxed); }
inline bool DetailsWanted() noexcept { return details_wanted.load(std::memory_order_relaxed); }
inline bool ObserveWanted(Reader consumer) noexcept { return DetailsWanted() || Wanted(consumer); }

// A preview is the private output of the accepted consumer's diagnostic
// shader, not the game's motion/depth resources or a screenshot file. Lease
// it through the UI's actual GPU read fence. For implicit/native queues the
// readiness function may accept a read only on the ordered producer queue.
struct Preview {
  Details details;
  Request request;
  uint32_t width = 0, height = 0;
  uint64_t resource = 0; // native image/resource, on details.device
  uint64_t view = 0;     // optional read-ready view supplied by its producer
  uintptr_t shared_handle = 0; // process-local DX12 -> DX11 handle, owned by lease
  std::shared_ptr<void> lease;
  std::function<bool(uintptr_t)> ready;
  // Optional upload into a Vulkan GUI-owned SRV. Retains the actual
  // producer's diagnostic-only transport until that GUI read retires.
  uintptr_t vk_device = 0; // exact native Vulkan GUI device for this transport
  std::function<bool(reshade::api::device*, reshade::api::command_queue*,
                     reshade::api::resource*, reshade::api::resource_view*)> vk_import;
  // Optional reason from the diagnostic recorder, not the consumer's M/D
  // admission. Reports whether the comparison used an actual prior base.
  const char* history_status = nullptr;
  bool history_copied = false;
};

struct ConsumedState {
  std::mutex mutex;
  std::array<std::optional<Details>, 3> details;
  std::array<std::deque<std::shared_ptr<const Preview>>, 3> previews;
};
inline ConsumedState consumed;

inline void StampDetails(Details& value) {
  if (!value.frame_serial) value.frame_serial = serial.fetch_add(1) + 1u;
  if (!value.observed_ns) value.observed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline void PublishDetails(Details value) {
  StampDetails(value);
  std::deque<std::shared_ptr<const Preview>> old;
  {
    std::lock_guard lock(consumed.mutex);
    const auto index = static_cast<size_t>(value.consumer);
    consumed.details[index] = value;
    if (value.color_only) old.swap(consumed.previews[index]);
  }
}

inline std::optional<Details> ReadDetails(Reader reader) {
  std::lock_guard lock(consumed.mutex);
  return consumed.details[static_cast<size_t>(reader)];
}

inline void PublishPreview(std::shared_ptr<const Preview> preview) {
  if (!preview || !preview->resource || preview->details.color_only) return;
  std::shared_ptr<const Preview> old;
  {
    std::lock_guard lock(consumed.mutex);
    const auto index = static_cast<size_t>(preview->details.consumer);
    if (consumed.details[index] && consumed.details[index]->color_only) return;
    auto& frames = consumed.previews[index];
    // Retain newest observed submissions; producer/GUI independently own
    // their leases. Release outside the receipt lock (resource callbacks).
    frames.push_back(std::move(preview));
    if (frames.size() > 3) {
      old = std::move(frames.front());
      frames.pop_front();
    }
  }
}

inline std::shared_ptr<const Preview> ReadPreview(Reader reader, uintptr_t device = 0, uintptr_t queue = 0) {
  const auto request = GetRequest();
  if (request.mode == Mode::OFF || request.consumer != reader) return {};
  std::deque<std::shared_ptr<const Preview>> frames;
  {
    std::lock_guard lock(consumed.mutex);
    frames = consumed.previews[static_cast<size_t>(reader)];
  }
  for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
    const auto& preview = *it;
    if (preview->request.generation != request.generation || preview->request.mode != request.mode
        || (device && preview->details.device != device && preview->vk_device != device)) continue;
    if (!preview->ready || preview->ready(queue)) return preview;
  }
  return {};
}

inline void ForgetConsumed(uintptr_t device) {
  // Called on owner/device retirement, not for each application frame.
  std::array<std::deque<std::shared_ptr<const Preview>>, 3> retired;
  {
    std::lock_guard lock(consumed.mutex);
    for (auto& value : consumed.details) if (value && value->device == device) value.reset();
    for (size_t index = 0; index < consumed.previews.size(); ++index) {
      auto& frames = consumed.previews[index];
      for (auto it = frames.begin(); it != frames.end();) {
        if ((*it)->details.device == device) {
          retired[index].push_back(std::move(*it));
          it = frames.erase(it);
        } else ++it;
      }
    }
  }
}

inline std::array<uint32_t, 2> PreviewExtent(uint32_t width, uint32_t height) noexcept {
  if (!width || !height) return {};
  // Same bound as the existing offline viewer's thumbnail. Source rects are
  // unchanged, independently of the display size (not an input restriction).
  const uint32_t step = ((std::max)(width, height) + 767u) / 768u;
  return {(width + step - 1u) / step, (height + step - 1u) / step};
}
} // namespace renodx::addons::dlss5::ui::layer_view
