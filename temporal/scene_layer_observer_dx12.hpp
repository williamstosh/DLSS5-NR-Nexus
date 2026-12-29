/*
 * Copyright (C) 2026
 * Copyright (c) 2026 ImDreamt
 * Portions adapted from MFG Unlocker, Copyright (c) 2026 Michael Robles.
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside each DX12 source adapter after its Snapshot type. The
// application and the standalone Bridge observe different command lists.
struct Sources;

struct Output {
  uint64_t buffer;
  D3D12_RESOURCE_DESC shape;
  std::weak_ptr<Sources> sources;
  bool display = false;
  std::atomic_uint32_t distance = 0;  // Shortest observed path to a swap buffer.
  std::atomic_bool attached = true;
  std::atomic_bool joined = false;
  std::atomic_bool redraw = false;
  std::weak_ptr<Output> raw;
  ::scene_feed::order::Placement placement;
  uint32_t score = 0;
  InterfaceDraws interface_draws;
  uint64_t queue = 0;
  Boundary<Snapshot> current;
#if defined(NR_SCENE_LAYER_PROBE_DX12)
  LayerProbe probe;
#endif
};

// Shared by rotating swap buffers. Only learn textures actually shown by
// this stream. The observer owns no references to application resources.
struct Sources {
  std::array<std::shared_ptr<Output>, 4> pictures;
  size_t next = 0;
};

struct Write : Drawing<Snapshot> {
  std::shared_ptr<Output> source;
  Drawing<Snapshot> prefix;
  InterfaceDraws interface_draws;
  bool sampled = false;
  bool discarded = false;
#if defined(NR_SCENE_LAYER_PROBE_DX12)
  LayerProbe probe;
#endif

  void Lose() {
    Drawing<Snapshot>::Lose();
    source.reset();
    prefix = {};
    sampled = false;
  }

  void Replace(bool uncertain_layer = false) {
    Drawing<Snapshot>::Replace(uncertain_layer);
    source.reset();
    prefix = {};
    sampled = false;
  }
};

inline std::mutex output_mutex;
inline std::unordered_map<uint64_t, std::weak_ptr<Output>> outputs;
inline std::atomic_bool watching = false;
inline std::mutex pool_mutex;
inline std::vector<Snapshot> snapshots, redrawn;

struct RecordingFields {
  uint64_t generation = 0;
  D3D12_VIEWPORT viewport{};
  api::pipeline pipeline{};
  DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
  bool depth = false;
  std::shared_ptr<Output> target;
  std::unordered_map<std::shared_ptr<Output>, Write> writes;
};

inline std::shared_ptr<Output> Lookup(uint64_t buffer) {
  std::lock_guard lock(output_mutex);
  const auto it = outputs.find(buffer);
  return it == outputs.end() ? nullptr : it->second.lock();
}

inline bool Replayable(const D3D12_RESOURCE_DESC& shape) {
  return shape.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && shape.MipLevels == 1
      && shape.DepthOrArraySize == 1 && shape.SampleDesc.Count == 1
      && (shape.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
      && !(shape.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS);
}

// Learn only offscreen textures feeding a last copy or fullscreen draw.
inline void Forget(const std::shared_ptr<Output>& image) {
  if (!image) return;
  const auto it = outputs.find(image->buffer);
  if (it != outputs.end() && it->second.lock() == image) {
    outputs.erase(it);
  }
  image->attached.store(false, std::memory_order_release);
  image->current = {};
}

inline void DestroyResource(api::device* device, api::resource resource) {
  if (!watching.load(std::memory_order_relaxed) || device->get_api() != api::device_api::d3d12) return;
  std::lock_guard lock(output_mutex);
  const auto it = outputs.find(resource.handle);
  if (it != outputs.end()) {
    Forget(it->second.lock());
  }
}

inline std::shared_ptr<Output> Learn(const Output& target, uint64_t image, bool joined) {
  if (!image || image == target.buffer) return {};
  const auto sources = target.sources.lock();
  if (!sources) return {};
  std::lock_guard lock(output_mutex);
  if (!target.attached.load(std::memory_order_acquire)) return {};
  const auto distance = target.distance.load(std::memory_order_relaxed) + 1;
  if (const auto it = outputs.find(image); it != outputs.end()) {
    auto known = it->second.lock();
    if (!known || known->display || known->sources.lock() != sources) return {};
    if (distance <= known->distance.load(std::memory_order_relaxed)) {
      known->distance.store(distance, std::memory_order_relaxed);
      known->joined.store(joined, std::memory_order_relaxed);
    }
    return known;
  }
  // Follow a displayed picture upstream within the existing slots. An
  // earlier pass cannot evict the intermediate that actually reaches the
  // screen, even when the game rotates several such intermediates.
  auto& pictures = sources->pictures;
  size_t next = pictures.size();
  auto furthest = distance;
  for (size_t i = 0; i < pictures.size(); ++i) {
    const auto index = (sources->next + i) % pictures.size();
    const auto& entry = pictures[index];
    if (!entry || !entry->attached.load(std::memory_order_relaxed)) {
      next = index;
      break;
    }
    const auto depth = entry->distance.load(std::memory_order_relaxed);
    if (depth > furthest || (depth == furthest && next == pictures.size())) {
      next = index;
      furthest = depth;
    }
  }
  if (next == pictures.size()) return {};
  const auto shape = reinterpret_cast<ID3D12Resource*>(image)->GetDesc();
  if (!Replayable(shape)) return {};
  auto known = std::make_shared<Output>();
  known->buffer = image;
  known->shape = shape;
  known->placement = scene_feed::placement_dx12::PlacementOf(reinterpret_cast<ID3D12Resource*>(image));
  known->sources = sources;
  known->distance.store(distance, std::memory_order_relaxed);
  known->joined.store(joined, std::memory_order_relaxed);
  auto& slot = pictures[next];
  sources->next = next + 1;
  Forget(slot);
  slot = known;
  outputs[image] = known;
  return known;
}

inline bool SameImage(const D3D12_RESOURCE_DESC& source, const D3D12_RESOURCE_DESC& output) {
  const auto format = Pictures::InputFormat(output.Format);
  return source.Width == output.Width && source.Height == output.Height && format != DXGI_FORMAT_UNKNOWN
      && (Pictures::InputFormat(source.Format) == format || layers::Holds(source.Format, format));
}

struct WatchedOutputs {
  std::vector<std::shared_ptr<Output>> buffers;
  std::shared_ptr<Sources> sources;
  std::weak_ptr<Output> raw;
  Origin origin = Origin::NONE;
  scene_feed::layer_rule::Sample rule;
#if defined(NR_SCENE_LAYER_PROBE_DX12)
  LayerProbe probe;
  struct Votes {
    uint64_t id;
    DXGI_FORMAT format;
    uint32_t score;
    layers::Apart draws;
  };
  std::array<Votes, std::tuple_size_v<decltype(Sources::pictures)>> tracked_inputs{};
#endif

  void RedrawLast() const {
    if (const auto source = raw.lock(); source && source->attached.load(std::memory_order_acquire)
        && source->sources.lock() == sources) {
      source->redraw.store(true, std::memory_order_relaxed);
    }
  }

  void Detach() {
    std::lock_guard lock(output_mutex);
    for (const auto& buffer : buffers) {
      Forget(buffer);
    }
    if (sources) {
      for (const auto& image : sources->pictures) {
        Forget(image);
      }
    }
    watching.store(!outputs.empty(), std::memory_order_release);
  }

  void Watch(api::swapchain* chain) {
    for (uint32_t i = 0; i < chain->get_back_buffer_count(); ++i) {
      const auto buffer = chain->get_back_buffer(i).handle;
      if (!buffer || std::ranges::any_of(buffers, [=](const auto& entry) { return entry->buffer == buffer; })) continue;
      const auto desc = reinterpret_cast<ID3D12Resource*>(buffer)->GetDesc();
      if (desc.SampleDesc.Count != 1 || desc.DepthOrArraySize != 1 || desc.MipLevels != 1
          || layers::Storage(desc.Format) == DXGI_FORMAT_UNKNOWN) continue;
      auto output = std::make_shared<Output>();
      if (!sources) {
        sources = std::make_shared<Sources>();
      }
      output->sources = sources;
      output->display = true;
      output->buffer = buffer;
      output->shape = desc;
      buffers.emplace_back(output);
      std::lock_guard lock(output_mutex);
      outputs[buffer] = output;
      watching.store(true, std::memory_order_release);
    }
  }

  Snapshot Take(uint64_t buffer, bool& whole) {
    whole = false;
    raw.reset();
    origin = Origin::NONE;
    rule = {};
#if defined(NR_SCENE_LAYER_PROBE_DX12)
    probe = {};
    tracked_inputs = {};
    size_t tracked = 0;
    const bool enabled = temporal_backend::xefg_stage_timing::Enabled();
#endif
    std::lock_guard lock(output_mutex);
    if (sources) {
      for (const auto& image : sources->pictures) {
        if (!image) continue;
        image->current = {};
        image->queue = 0;
        auto& votes = image->interface_draws.draws;
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        if (enabled) tracked_inputs[tracked++] = {image->buffer, image->shape.Format, image->score, votes};
        image->probe = {};
#endif
        image->score = layers::Apartness(image->score, votes);
        votes = {};
      }
    }
    for (auto& entry : buffers) {
      if (entry->buffer == buffer) {
        auto boundary = std::exchange(entry->current, {});
#if defined(NR_SCENE_LAYER_PROBE_DX12)
        probe = std::exchange(entry->probe, {});
#endif
        raw = std::exchange(entry->raw, {});
        whole = boundary.NothingOver();
        if (boundary.frame.Kept()) {
          origin = boundary.origin;
          rule = boundary.rule;
          return std::move(boundary.before);
        }
      }
    }
    return {};
  }
};
