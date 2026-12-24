/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)
#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include "../submission_tracker.hpp"

namespace renodx::addons::dlss5::dlss_mfg_phase_probe {
namespace internal {

using Clock = std::chrono::steady_clock;
constexpr uint32_t WIDTH = 192, HEIGHT = 96, MAX_GROUPS = 12;
// A single chunk in hex plus the receipt must fit the 64 KiB control frame.
constexpr uint32_t CHUNK = 24 * 1024;
static_assert(WIDTH * 4 % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT == 0 && WIDTH * HEIGHT * 4 % CHUNK == 0);

struct Group {
  uint64_t epoch = 0, sequence = 0;
  uint32_t count = 0, first = 0, mask = 0;
  std::array<std::shared_ptr<submission::RecordingStatus>, 5> recordings;
};

struct Batch {
  std::string id;
  std::string_view phase = "idle", reason;
  Clock::time_point deadline;
  uint32_t x = UINT32_MAX, y = UINT32_MAX, bytes = 0, requested = 0, groups = 0, planes = 0;
  uint64_t source_width = 0;
  uint32_t source_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  std::array<Group, MAX_GROUPS> records;
  Microsoft::WRL::ComPtr<IUnknown> device_identity;
  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
};

struct State {
  std::shared_mutex mutex;
  std::atomic_bool accepting{false}, pending{false};
  Batch batch;
};
static State state;

inline void Stop(std::string_view phase, std::string_view reason) noexcept {
  state.accepting.store(false, std::memory_order_release);
  state.batch.phase = phase;
  state.batch.reason = reason;
}

}  // namespace internal

inline bool Capturing() noexcept {
  return internal::state.accepting.load(std::memory_order_acquire);
}

inline void Decline(std::string_view reason) noexcept {
  std::unique_lock lock(internal::state.mutex);
  if (internal::state.accepting.load(std::memory_order_relaxed)) internal::Stop("failed", reason);
}

// The current backbuffer is the right endpoint. Its predecessor is the B
// from the preceding group, only when epoch and source sequence are contiguous.
inline void Record(uint64_t epoch, uint64_t sequence, uint32_t count, uint32_t index,
                   ID3D12GraphicsCommandList* list, ID3D12Resource* base, ID3D12Resource* output) noexcept {
  using namespace internal;
  if (!Capturing()) return;
  std::unique_lock lock(state.mutex);
  if (!state.accepting.load(std::memory_order_relaxed)) return;
  auto& b = state.batch;
  if (Clock::now() >= b.deadline) return Stop("failed", "capture_timeout");
  if (!list || !base || !output || base == output || !epoch || !sequence || count < 1 || count > 5 || !index || index > count) {
    return Stop("failed", "invalid_request");
  }
  if (!b.groups && index != 1) return;  // Armed during a group.
  try {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<IUnknown> identity;
    if ((list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT && list->GetType() != D3D12_COMMAND_LIST_TYPE_COMPUTE)
        || FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || !device || FAILED(device.As(&identity))
        || !identity || (b.device_identity && b.device_identity.Get() != identity.Get())) {
      return Stop("failed", "invalid_list_or_device");
    }
    const auto desc = output->GetDesc();
    const auto source = base->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || source.Dimension != desc.Dimension
        || desc.SampleDesc.Count != 1 || source.SampleDesc.Count != 1 || source.Format != desc.Format
        || source.Width != desc.Width || source.Height != desc.Height || desc.Width < WIDTH || desc.Height < HEIGHT
        || desc.MipLevels != 1 || source.MipLevels != 1 || desc.DepthOrArraySize != 1 || source.DepthOrArraySize != 1) {
      return Stop("failed", "unsupported_texture");
    }
    if (!b.buffer) {
      uint32_t pixel_bytes = 4;
      switch (desc.Format) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT: pixel_bytes = 8; break;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UNORM: break;
        default: return Stop("failed", "unsupported_format");
      }
      b.bytes = WIDTH * HEIGHT * pixel_bytes;
      b.format = desc.Format;
      b.source_width = desc.Width;
      b.source_height = desc.Height;
      b.device_identity = std::move(identity);
      if (b.x == UINT32_MAX) b.x = static_cast<uint32_t>((desc.Width - WIDTH) / 2);
      if (b.y == UINT32_MAX) b.y = (desc.Height - HEIGHT) / 2;
      constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC buffer{
          .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = uint64_t{b.bytes} * b.requested * 6,
          .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {.Count = 1},
          .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                     D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&b.buffer)))) {
        return Stop("failed", "readback_allocation");
      }
    }
    if (desc.Format != b.format || desc.Width != b.source_width || desc.Height != b.source_height
        || b.x > desc.Width - WIDTH || b.y > desc.Height - HEIGHT) {
      return Stop("failed", "invalid_region");
    }
    if (index == 1) {
      if (b.groups) {
        const auto& prev = b.records[b.groups - 1];
        if (prev.epoch != epoch || prev.sequence >= sequence || prev.mask != (1u << prev.count) - 1u) {
          return Stop("failed", "source_discontinuity");
        }
      }
      auto& next = b.records[b.groups++];
      next.epoch = epoch;
      next.sequence = sequence;
      next.count = count;
      next.first = b.planes;
      b.planes += count + 1;
    }
    auto& group = b.records[b.groups - 1];
    if (group.epoch != epoch || group.sequence != sequence || group.count != count
        || group.recordings[index - 1]) return Stop("failed", "inconsistent_phase");
    // Register before recording any copy. Reset without execution can
    // retire a resource, but cannot supply valid pixels.
    group.recordings[index - 1] = submission::ObserveRecording(list, nullptr, true);
    submission::TrackUse(list, b.buffer.Get());
    const auto copy = [&](ID3D12Resource* image, D3D12_RESOURCE_STATES before, uint32_t plane) {
      D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {image, 0, before, D3D12_RESOURCE_STATE_COPY_SOURCE}};
      const D3D12_TEXTURE_COPY_LOCATION src{.pResource = image, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                            .SubresourceIndex = 0};
      const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = b.buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = {.Offset = uint64_t{plane} * b.bytes, .Footprint = {b.format, WIDTH, HEIGHT, 1, b.bytes / HEIGHT}}};
      const D3D12_BOX box{b.x, b.y, 0, b.x + WIDTH, b.y + HEIGHT, 1};
      list->ResourceBarrier(1, &barrier);
      list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
      list->ResourceBarrier(1, &barrier);
    };
    if (index == 1) {
      copy(base, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, group.first);
    }
    copy(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, group.first + index);
    group.mask |= 1u << (index - 1);
    if (b.groups == b.requested && group.mask == (1u << count) - 1u) {
      Stop("draining", "");
      b.deadline = Clock::now() + std::chrono::seconds(4);
    }
  } catch (...) {
    Stop("failed", "recording_failed");
  }
}

// Only called after normal submission pruning, or from an explicit status
// request. The SDK's input fence and the CPU return from Present are not
// completion proofs for writes on a borrowed command list.
inline void Poll() noexcept {
  using namespace internal;
  if (!state.pending.load(std::memory_order_acquire)) return;
  std::unique_lock lock(state.mutex);
  auto& b = state.batch;
  if (Clock::now() >= b.deadline && (b.phase == "recording" || b.phase == "draining" || b.phase == "ready")) {
    Stop("failed", b.phase == "recording" ? "capture_timeout" : b.phase == "draining" ? "submission_timeout" : "read_timeout");
  }
  if (b.phase == "recording" || b.phase == "ready") return;
  if (!submission::ResourceReleasable(b.buffer.Get())) return;
  if (b.phase == "draining") {
    std::lock_guard tracker_lock(submission::tracker_mutex);
    bool valid = true;
    for (uint32_t g = 0; g < b.groups; ++g) {
      const auto& group = b.records[g];
      for (uint32_t p = 0; p < group.count; ++p) {
        const auto& r = group.recordings[p];
        valid &= r && r->completed_healthy && r->completed_submission_count == 1
              && std::ranges::find(r->completed_uses, b.buffer.Get()) != r->completed_uses.end();
      }
    }
    if (valid) {
      b.phase = "ready";
      b.deadline = Clock::now() + std::chrono::seconds(30);
      return;
    }
    Stop("failed", "missing_or_replayed_submission");
  }
  b.buffer.Reset();
  b.device_identity.Reset();
  state.pending.store(false, std::memory_order_release);
}

inline void Shutdown() noexcept {
  {
    std::unique_lock lock(internal::state.mutex);
    internal::Stop("cancelled", "shutdown");
  }
  Poll();
}

inline nlohmann::json Execute(const nlohmann::json& request, const nlohmann::json& identity, bool tracking) {
  using namespace internal;
  using Json = nlohmann::json;
  Poll();
  std::unique_lock lock(state.mutex);
  auto& b = state.batch;
  const auto reject = [&](const char* reason) {
    return Json{{"id", request.at("id")}, {"ok", false}, {"status", "rejected"}, {"reason", reason}, {"state", identity}};
  };
  const auto capture_id = request.find("capture_id");
  if (capture_id == request.end() || !capture_id->is_string() || capture_id->get_ref<const std::string&>().empty()
      || capture_id->get_ref<const std::string&>().size() > 64) return reject("invalid_capture_id");
  const auto& id = capture_id->get_ref<const std::string&>();
  const auto action = request.value("action", Json(nullptr));
  const auto number = [&](const char* key) {
    const auto it = request.find(key);
    if (it == request.end() || !it->is_number_unsigned() || *it >= UINT32_MAX) return UINT32_MAX;
    return it->get<uint32_t>();
  };
  Json extra = Json::object();
  if (action == "arm") {
    if (!tracking) return reject("tracking_unavailable");
    if (state.pending.load(std::memory_order_relaxed)) return reject("capture_busy");
    const auto frames = number("frames");
    if (!frames || frames > MAX_GROUPS) return reject("invalid_frames");
    const auto x = number("x"), y = number("y");
    if ((request.contains("x") && x > 16384) || (request.contains("y") && y > 16384)) return reject("invalid_roi");
    b = Batch{.id = id, .phase = "recording", .deadline = Clock::now() + std::chrono::seconds(3),
              .x = x, .y = y, .requested = frames};
    state.pending.store(true, std::memory_order_release);
    state.accepting.store(true, std::memory_order_release);
  } else if (id != b.id) {
    return reject("capture_id_mismatch");
  } else if (action == "cancel") {
    Stop("cancelled", "cancelled");
    lock.unlock();
    Poll();
    lock.lock();
    if (b.id != id) return reject("capture_id_mismatch");
  } else if (action == "read") {
    const auto plane = number("plane"), offset = number("offset");
    if (b.phase != "ready" || !b.buffer) return reject("not_ready");
    if (plane >= b.planes || offset >= b.bytes || offset % CHUNK) return reject("invalid_chunk");
    const SIZE_T start = SIZE_T{plane} * b.bytes + offset;
    const D3D12_RANGE range{start, start + CHUNK}, written{};
    std::string hex(CHUNK * 2, '0');
    void* address = nullptr;
    if (FAILED(b.buffer->Map(0, &range, &address)) || !address) {
      Stop("failed", "map_failed");
      return reject("map_failed");
    }
    constexpr char DIGITS[] = "0123456789abcdef";
    const auto* data = static_cast<const uint8_t*>(address) + start;
    for (uint32_t i = 0; i < CHUNK; ++i) {
      hex[2 * i] = DIGITS[data[i] >> 4];
      hex[2 * i + 1] = DIGITS[data[i] & 15];
    }
    b.buffer->Unmap(0, &written);
    extra = {{"plane", plane}, {"offset", offset}, {"hex", std::move(hex)}};
  } else if (action == "status") {
    auto& groups = extra["records"] = Json::array();
    for (uint32_t i = 0; i < b.groups; ++i) {
      const auto& g = b.records[i];
      Json recordings = Json::array();
      for (uint32_t phase = 0; phase < g.count; ++phase) {
        const auto& recording = g.recordings[phase];
        if (!recording) {
          recordings.push_back(nullptr);
          continue;
        }
        const auto proof = submission::NativeRecordingReceipt(*recording, b.buffer.Get());
        recordings.push_back({{"list", recording->list}, {"generation", recording->generation},
                              {"commands_closed", recording->commands_closed.load()}, {"submitted", recording->submitted.load()},
                              {"retired_recording", recording->closed.load()}, {"proof", static_cast<uint32_t>(proof.state)},
                              {"fence", reinterpret_cast<uintptr_t>(proof.fence.fence)}, {"fence_value", proof.value},
                              {"completed_value", proof.completed_value}});
      }
      groups.push_back({{"epoch", g.epoch}, {"sequence", g.sequence}, {"count", g.count}, {"mask", g.mask}, {"first", g.first},
                        {"recordings", std::move(recordings)}});
    }
    extra["readback_retired"] = submission::ResourceReleasable(b.buffer.Get());
  } else {
    return reject("invalid_action");
  }
  Json result{{"capture_id", id}, {"phase", b.phase}, {"reason", b.reason}, {"groups", b.groups}, {"planes", b.planes},
              {"x", b.x}, {"y", b.y}, {"width", WIDTH}, {"height", HEIGHT}, {"format", static_cast<uint32_t>(b.format)},
              {"plane_bytes", b.bytes}, {"chunk_bytes", CHUNK}, {"pending", state.pending.load()}};
  result.update(extra);
  return {{"id", request.at("id")}, {"ok", true}, {"status", "observed"}, {"capture", std::move(result)}, {"state", identity}};
}

}  // namespace renodx::addons::dlss5::dlss_mfg_phase_probe
#endif
