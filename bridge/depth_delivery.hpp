/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "../temporal_backend_api.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "../temporal/scene_rule.hpp"
#endif
#include "identity.hpp"
#include "protocol.hpp"
#include "scene_transport.hpp"

namespace renodx::addons::dlss5::bridge {

// Private to the x64 Carrier and its add-on. Only the frame key may be
// retained between Record and Submitted. Never put this view in the mailbox.
struct DepthKey {
  uint64_t generation = 0, sequence = 0, display_epoch = 0;
  bool operator==(const DepthKey&) const = default;
};

struct DepthHistory {
  uint64_t resource_generation = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t reversed = 0;  // Original device Z. The delivered SRV is always near-one.
  uint32_t before_clear = 0;
  bool operator==(const DepthHistory&) const = default;
};

struct DepthDelivery {
  DepthKey key;
  IUnknown* application = nullptr;
  IUnknown* application_color = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Device* device = nullptr;
  ID3D12Resource* image = nullptr;
  DepthHistory history;
  uint32_t width = 0, height = 0;
  bool requested = false, reading = false;
  ID3D12Fence* completion = nullptr;
  uint64_t value = 0;

  // The caller can unwrap ReShade on both sides. A request without an
  // image is how the first eligible frame starts the optional producer.
  bool Request(const SourceIdentity& source, IUnknown* chain, IUnknown* color,
               ID3D12CommandQueue* commands, ID3D12Device* owner, uint32_t w, uint32_t h,
               const auto& same) noexcept {
    if (requested || source.publisher_thread != GetCurrentThreadId() || source.redraw || source.editing
        || !source.sequence || key != DepthKey{source.generation, source.sequence, source.display_epoch}
        || w != width || h != height || !same(application, chain) || !same(application_color, color)
        || !same(queue, commands) || !same(device, owner)) return false;
    requested = true;
    return true;
  }

  bool BeginRead(bool motion = false) noexcept {
    if (!requested || (!motion && (!image || !history.resource_generation)) || reading || value) return false;
    reading = true;
    // Until the consumer resolves the list, the early color-copy signal
    // cannot prove that this shared image is safe to overwrite.
    value = UINT64_MAX;
    return true;
  }

  bool Resolve(ID3D12Fence* fence, uint64_t point, const auto& same) noexcept {
    if (!std::exchange(reading, false)) return false;
    if (!fence && !point) {
      value = 0;  // Explicitly discarded. No command referencing this SRV ran.
      return true;
    }
    if (!fence || !point || point == UINT64_MAX) return false;
    ID3D12Device* owner = nullptr;
    if (FAILED(fence->GetDevice(IID_PPV_ARGS(&owner)))) return false;
    const bool valid = same(device, owner);
    owner->Release();
    if (!valid) return false;
    fence->AddRef();  // Transferred to the import at the end of this Present.
    completion = fence;
    value = point;
    return true;
  }
};
static_assert(std::is_standard_layout_v<DepthDelivery> && std::is_trivially_copyable_v<DepthDelivery>);

// Retain the original depth-only query and its layout for an older add-on.
// Both views refer to the same borrowed image and the same release point.
struct SceneDelivery {
  DepthDelivery depth;
  SceneProjection camera;
  bool camera_requested = false;
  bool discovery_depth = true;  // Older add-ons also route legacy depth through Scene Feed.
  bool need_depth = true, motion_requested = false, discover_requested = false;
  bool raster_requested = false;
  ID3D12Resource* motion = nullptr;
  SceneFrame fields;
  bool have_motion = false;
  bool have_depth = false;
  ScreenRequest screen;  // Occupies the existing tail padding.

  void Source(const Route& route, const Frame& frame) noexcept {
    camera = frame.depth.camera;
    fields = frame.scene;
    // Do not interpret v11 wire padding as a second active rectangle.
    fields.depth_width = fields.depth_height = 0;
    fields.has_depth = frame.scene.has_depth && ActiveSceneRegion(route, frame.scene);
  }

  void Decoded(ID3D12Resource* vectors, const MotionCandidate& raw) noexcept {
    if (fields.has_depth == 1 && (fields.width != raw.width || fields.height != raw.height)) {
      fields.depth_width = static_cast<uint16_t>(fields.width);
      fields.depth_height = static_cast<uint16_t>(fields.height);
      fields.has_depth = SceneFrame::SEPARATE_DEPTH;
    }
    motion = vectors;
    fields.width = raw.width;
    fields.height = raw.height;
    fields.reference = raw.reference;
    fields.kind = MotionKind::DISCOVERED;
  }
};
static_assert(offsetof(SceneDelivery, have_depth) + 7 == sizeof(SceneDelivery));
static_assert(std::is_standard_layout_v<SceneDelivery> && offsetof(SceneDelivery, depth) == 0);

// An optional extension to the carrier-local query. Older add-ons request
// the original prefix. Older carriers decline the larger size.
struct SceneDeliveryEx {
  SceneDelivery scene;
  ID3D12Resource* hudless = nullptr;
  bool hudless_requested = false;
  // The carrier can report that the colour is already the clean image.
  // An older add-on leaves this former padding byte untouched.
  uint8_t layer = 0;
  static constexpr uint8_t NOTHING_OVER = 0x51;
  // Feedback for a submitted offscreen image that needs the game's
  // display transform. A quiet frame has no separate texture.
  static constexpr uint8_t REDRAW = 0x52;
  bool NothingOver() const noexcept { return layer == NOTHING_OVER; }
  // The x64 query already pads to the next fence pointer.
  SceneLens::Kind projection = SceneLens::Kind::UNKNOWN;
  float vertical_focal = 0.f;
  // The GPU detector submits independently from M/D. Keep both existing
  // queue points until this slot is safe for the source to write again.
  ID3D12Fence* completion = nullptr;
  uint64_t value = 0;
  // Same imported slot, queue and retirement point as scene.motion.
  // Never post the borrowed pointer in the source-process mailbox.
  temporal_backend::SparseMotionDx12 sparse;
};
static_assert(offsetof(SceneDeliveryEx, completion) == offsetof(SceneDeliveryEx, hudless_requested) + 8);
static_assert(std::is_standard_layout_v<SceneDeliveryEx> && offsetof(SceneDeliveryEx, scene) == 0);

// Preserve every existing query prefix. The extra source facts are
// borrowed only inside the same Present as the delivery they describe.
struct SceneDeliverySample {
  SceneDeliveryEx delivery;
  SceneSupplement facts;
  ID3D12Resource* coverage = nullptr;
};
static_assert(std::is_standard_layout_v<SceneDeliverySample> && offsetof(SceneDeliverySample, delivery) == 0);

struct SceneLayerDelivery {
  SceneDeliverySample sample;
  scene_feed::layer_rule::Sample layer;
};
static_assert(std::is_standard_layout_v<SceneLayerDelivery> && offsetof(SceneLayerDelivery, sample) == 0);

#if defined(NR_NEXUS_DEV_CONTROL)
// Process-local Present scope only. Keep the entire production prefix so
// either module can be upgraded independently, with no mailbox ABI change.
struct SceneRuleDelivery {
  SceneLayerDelivery layers;
  scene_feed::database::RuleUse decoder;
};
static_assert(std::is_standard_layout_v<SceneRuleDelivery> && offsetof(SceneRuleDelivery, layers) == 0);
#endif

struct CarrierPhase {
  bool known = false, shifted = false, game = false;
};

// Declaration prevents adding a second raster offset but cannot supply a
// missing value. A mixed raster has no single phase for the whole picture.
inline CarrierPhase ResolveCarrierPhase(const SceneFrame& fields, const SceneSupplement* facts) noexcept {
  const bool measured = fields.jitter_known || (facts && facts->jitter_known);
  const bool known = measured && !(facts && facts->jitter_mixed)
      && std::isfinite(fields.jitter_u) && std::isfinite(fields.jitter_v);
  const bool shifted = fields.jitter_known == 2;
  return {.known = known, .shifted = known && shifted,
          .game = (facts && facts->jitter_declared) || (known && !shifted && (fields.jitter_u || fields.jitter_v))};
}

using QueryDepthDelivery = DepthDelivery*(WINAPI*)(uint32_t, const DepthKey*) noexcept;

#if defined(NR_NEXUS_CARRIER_HOST)
class DepthScope {
 public:
  explicit DepthScope(DepthDelivery& view) noexcept : view_(view), previous_(std::exchange(current_, this)) {}
  explicit DepthScope(SceneDelivery& scene) noexcept : DepthScope(scene.depth) { size_ = sizeof(scene); }
  explicit DepthScope(SceneDeliveryEx& extra) noexcept : DepthScope(extra.scene) { size_ = sizeof(extra); }
  explicit DepthScope(SceneDeliverySample& sample) noexcept : DepthScope(sample.delivery) { size_ = sizeof(sample); }
  explicit DepthScope(SceneLayerDelivery& packet) noexcept : DepthScope(packet.sample) { size_ = sizeof(packet); }
#if defined(NR_NEXUS_DEV_CONTROL)
  explicit DepthScope(SceneRuleDelivery& packet) noexcept : DepthScope(packet.layers) { size_ = sizeof(packet); }
#endif
  ~DepthScope() { current_ = previous_; }
  DepthScope(const DepthScope&) = delete;
  DepthScope& operator=(const DepthScope&) = delete;

  static DepthDelivery* Find(const DepthKey& key, uint32_t size = sizeof(DepthDelivery)) noexcept {
    if (!current_ || current_->view_.key != key || size > current_->size_) return nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (size == sizeof(SceneRuleDelivery)) return &current_->view_;
#endif
    if (size == sizeof(DepthDelivery) || size == sizeof(SceneDelivery)
        || size == sizeof(SceneDeliveryEx) || size == sizeof(SceneDeliverySample)
        || size == sizeof(SceneLayerDelivery)) return &current_->view_;
    return nullptr;
  }

 private:
  static inline thread_local DepthScope* current_ = nullptr;
  DepthDelivery& view_;
  DepthScope* previous_;
  uint32_t size_ = sizeof(DepthDelivery);
};

extern "C" __declspec(dllexport) DepthDelivery* WINAPI NexusQueryCarrierDepthV1(
    uint32_t size, const DepthKey* key) noexcept {
  return key ? DepthScope::Find(*key, size) : nullptr;
}
static_assert(std::is_same_v<decltype(&NexusQueryCarrierDepthV1), QueryDepthDelivery>);
#endif

inline QueryDepthDelivery CarrierSceneQuery() noexcept {
  static const auto query = std::bit_cast<QueryDepthDelivery>(
      GetProcAddress(GetModuleHandleW(nullptr), "NexusQueryCarrierDepthV1"));
  return query;
}

inline const SceneDeliverySample* CurrentSceneSample(const DepthKey& key) noexcept {
  const auto query = CarrierSceneQuery();
  return query ? reinterpret_cast<const SceneDeliverySample*>(query(sizeof(SceneDeliverySample), &key)) : nullptr;
}

inline const SceneSupplement* CurrentSceneFacts(const DepthKey& key) noexcept {
  const auto* sample = CurrentSceneSample(key);
  return sample ? &sample->facts : nullptr;
}

inline SceneLayerDelivery* CurrentSceneLayer(const DepthKey& key) noexcept {
  const auto query = CarrierSceneQuery();
  return query ? reinterpret_cast<SceneLayerDelivery*>(query(sizeof(SceneLayerDelivery), &key)) : nullptr;
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline scene_feed::database::RuleUse CurrentSceneDecoder(const DepthDelivery& source) noexcept {
  const auto query = CarrierSceneQuery();
  const auto* view = query ? query(sizeof(SceneRuleDelivery), &source.key) : nullptr;
  return view == &source ? reinterpret_cast<const SceneRuleDelivery*>(view)->decoder : scene_feed::database::RuleUse{};
}
#endif

inline SceneDeliveryEx* CurrentSceneEx(const DepthKey& key) noexcept {
  const auto query = CarrierSceneQuery();
  return query ? reinterpret_cast<SceneDeliveryEx*>(query(sizeof(SceneDeliveryEx), &key)) : nullptr;
}

inline DepthDelivery* CurrentDepth(const DepthKey& key, SceneDelivery** scene = nullptr) noexcept {
  const auto query = CarrierSceneQuery();
  if (scene) {
    auto* view = query ? query(sizeof(SceneDelivery), &key) : nullptr;
    *scene = reinterpret_cast<SceneDelivery*>(view);
    if (view) return view;
  }
  return query ? query(sizeof(DepthDelivery), &key) : nullptr;
}

}  // namespace renodx::addons::dlss5::bridge
