/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <utility>

#include "../output_framerate.hpp"
#include "../scene_feed.hpp"
#include "../temporal/scene_audit_dx11.hpp"
#include "../temporal/scene_camera_dx11.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "../temporal/scene_capture_dx11.hpp"
#endif
#include "../temporal/scene_engine.hpp"
#include "../temporal/scene_graph_dx11.hpp"
#include "../temporal/scene_ue4_dx11.hpp"
#include "frame_dx11.hpp"
#include "scene_gate_dx11.hpp"
#include "scene_receipts_dx11.hpp"
#include "scene_taa_dx11.hpp"

namespace renodx::addons::dlss5::sr::scene_dx11 {

namespace feed = scene_feed::dx11;
namespace ue4 = feed::ue4;
using ue4::SHADER_CRC32;
using ue4::TAAU_SHADER_CRC32;
using FgOwnerFn = bool (*)(const output_framerate::OutputIdentity&);

struct Counts {
  scene_feed::engine::Result engine;
  uint64_t engine_matches = 0, engine_decodes = 0, audited = 0, depth_deliveries = 0;
  uint32_t audit_pairs = 0, audit_skipped = 0;
  ::scene_feed::live_policy::AuditState audit_state = ::scene_feed::live_policy::AuditState::eLearning;
  double audit_ratio = 0;
  bool audit_active = false, flip_known = false, partial_motion = false, depth_direction_known = false;
  bool depth_orientation_known = false, depth_flipped = false;
  uint32_t watch_windows = 0, motion_losses = 0, convention_votes = 0;
  uint32_t camera_frames = 0, jitter_candidates = 0, jitter_period = 0;
  bool phase_known = false, camera_pair = false;
  bool convention_known = false, raw_includes_jitter = false;
  uint64_t motion_checks = 0, motion_receipts = 0, motion_deliveries = 0;
  uint32_t native_pixels = 0, reconstructed_pixels = 0, unknown_pixels = 0;
  uint64_t matches = 0, decoded = 0, ambiguous = 0;
  uint64_t attempts = 0, bypassed = 0, failed = 0, commits = 0, undelivered = 0;
  uint64_t conditional = 0, original = 0, invalid_receipts = 0;
  uint64_t stale_generation = 0, write_rejected = 0;
  ue4::WriteFailure last_write_failure = ue4::WriteFailure::NONE;
  uint64_t upscaled_commits = 0, last_epoch = 0, last_sequence = 0;
  uint32_t render_width = 0, render_height = 0, output_width = 0, output_height = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  ue4::PhaseCounts ue4_phase;
  uint64_t decode_us = 0, gate_us = 0, evaluate_us = 0, write_us = 0;
  uint64_t unity_events = 0, unity_fields = 0, unity_attempts = 0, unity_commits = 0;
#endif

  void Delivered(const Receipt& frame) noexcept {
    ++commits;
    if (frame.render_width < frame.output_width && frame.render_height < frame.output_height) ++upscaled_commits;
    if (last_epoch == frame.epoch && last_sequence > frame.sequence) return;
    last_epoch = frame.epoch;
    last_sequence = frame.sequence;
    render_width = frame.render_width;
    render_height = frame.render_height;
    output_width = frame.output_width;
    output_height = frame.output_height;
  }
};

namespace internal {

// Both producers describe the same current application frame in normalized
// scene coordinates. Fill only missing planes; a camera color does not
// acquire the earlier pass's raster offset or exposure by sharing its M/D.
inline void CompleteCurrentGuides(ue4::Fields& fields, const ue4::Fields& other, bool motion_only = false) noexcept {
  if (!fields.frame.sequence || fields.frame.sequence != other.frame.sequence || fields.frame.epoch != other.frame.epoch
      || fields.width != other.width || fields.height != other.height
      || fields.frame.width != other.frame.width || fields.frame.height != other.frame.height) return;
  if (!fields.motion && other.motion) {
    fields.motion = other.motion;
    fields.coverage = other.coverage;
    fields.discovered_motion = other.discovered_motion;
#if defined(NR_NEXUS_DEV_CONTROL)
    fields.motion_id = other.motion_id;
    fields.rules.motion = other.rules.motion;
    fields.rules.object_input = other.rules.object_input;
    fields.rules.decode = other.rules.decode;
#endif
  }
  if (motion_only) return;
  if (!fields.depth && other.depth) {
    fields.depth = other.depth;
    fields.depth_id = other.depth_id;
#if defined(NR_NEXUS_DEV_CONTROL)
    fields.rules.depth = other.rules.depth;
#endif
  }
  fields.game_reset |= other.game_reset;
}

enum class MotionRead : uint8_t { NONE, PHASE, COVERAGE, READY };

struct Stream {
  ue4::Decoder decoder;
  std::unique_ptr<feed::MotionAudit> audit;
  TemporalPicture picture;
  feed::SceneCameraHistory camera;
  std::optional<bool> phase_flipped;
  MotionRead motion_pending = MotionRead::NONE;
  ue4::Fields fields;
  Gate gate;
  Receipts receipts;
  std::optional<Receipt> stretch;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> scratch;
  uint64_t qpc = 0;
  uint64_t last_reset = 0;
  RetireFn retire = nullptr;
  bool committed = false, scale_draw = false, camera_event = false;
  bool continuous = false;
  bool reset = true;

  ~Stream() {
    if (retire) {
      retire(Source::TEMPORAL, reinterpret_cast<uintptr_t>(this));
    }
  }
};

// The observer sees a single application output. Its borrowed context is an
// identity only. Move the stream out of the window for all GPU and SDK calls,
// including retirement. Explicit reset owns teardown outside loader lock.
struct Window {
  std::shared_mutex mutex;
  ID3D11DeviceContext* context = nullptr;
  uint64_t sequence = 0, epoch = 0, generation = 0;
  uint64_t scene_generation = 0;
  output_framerate::OutputIdentity output;
  FgOwnerFn fg_owner = nullptr;
  int64_t started_ns = 0, upstream_ns = 0;
  bool blocked = false, needs_fields = false, needs_motion = false, preparing = false;
  bool seen = false, camera_seen = false, camera_selected = false;
  bool temporal_qualified = false, camera_qualified = false;
  DispatchFnDx11 dispatch = nullptr;
  RetireFn retire = nullptr;
  Stream* stream = nullptr;
  // Unity's main-camera event and an earlier TAA observation have distinct
  // input histories. Neither observation is a delivery receipt for the other.
  Stream* camera_stream = nullptr;
  Counts counts;

  Stream*& Selected() noexcept { return camera_selected ? camera_stream : stream; }
  bool SelectedSeen() const noexcept { return camera_selected ? camera_seen : seen; }

  bool Current() const noexcept {
    return scene_feed::Enabled() && scene_generation == scene_feed::Generation();
  }
};
inline Window window;

}  // namespace internal

inline Counts Snapshot() noexcept {
  std::shared_lock lock(internal::window.mutex);
  return internal::window.counts;
}

// Another swapchain may present between two passes on this immediate
// context. Preserve the owner's trace and mark only the boundary for
// unlinked depth. An idle observer or an exhausted search can yield.
inline bool PeerPresent(ID3D11DeviceContext* context, const output_framerate::OutputIdentity& output,
                        int64_t begin_ns, bool requested) noexcept {
  output_framerate::OutputIdentity owner;
  {
    auto& window = internal::window;
    std::shared_lock lock(window.mutex);
    if (!context || context != window.context || !window.Current() || !window.output || window.output == output) {
      return false;
    }
    if (requested) {
      if (window.started_ns <= begin_ns) return false;
      const bool learning = feed::discovery::window.active.load(std::memory_order_acquire) == context;
      if (!learning && (!window.stream || !window.stream->fields.frame.sequence)
          && (!window.camera_stream || !window.camera_stream->fields.frame.sequence)) return false;
    }
    owner = window.output;
  }
  if (!output_framerate::IsCurrentOutput(owner)) return false;
  feed::discovery::PeerPresent(context);
  return true;
}

inline void Reset() noexcept {
  auto& window = internal::window;
  std::unique_ptr<internal::Stream> released, released_camera;
  {
    std::unique_lock lock(window.mutex);
    ++window.generation;
    window.context = nullptr;
    window.counts.audit_active = false;
    window.counts.engine = {};
    window.dispatch = nullptr;
    window.retire = nullptr;
    released.reset(std::exchange(window.stream, nullptr));
    released_camera.reset(std::exchange(window.camera_stream, nullptr));
    window.seen = window.camera_seen = window.camera_selected = false;
    window.temporal_qualified = window.camera_qualified = false;
  }
}

inline void OnPresent(ID3D11DeviceContext* context, uint64_t sequence, uint64_t epoch,
                      bool needs_fields, bool takeover, DispatchFnDx11 dispatch, RetireFn retire,
                      const output_framerate::OutputIdentity& output = {}, int64_t now_ns = 0, bool blocked = false,
                      FgOwnerFn fg_owner = nullptr, scene_feed::engine::Result engine = {},
                      bool needs_motion = true, bool preparing = false) noexcept {
  // The in-engine edit needs scene motion even if the only downstream
  // request is for depth. A depth-only watch must not suppress the game.
  const bool requested = takeover && needs_motion && dispatch && retire && enabled.load(std::memory_order_relaxed);
  const auto scene_generation = scene_feed::Generation();
  if (!scene_feed::Enabled() || !context || sequence == UINT64_MAX || (!needs_fields && !requested)) {
    Reset();
    return;
  }
  std::unique_ptr<internal::Stream> released, released_camera;
  auto& window = internal::window;
  std::unique_lock lock(window.mutex);
  const bool same_window = window.context == context && window.epoch == epoch && window.sequence == sequence
      && window.output == output && window.scene_generation == scene_generation;
  // A provider can run after TAA. Only the immediately preceding application
  // interval can suppress a later attempt. An allocated feature is not a vote.
  window.blocked = blocked || (same_window && window.upstream_ns > window.started_ns && window.upstream_ns <= now_ns);
  window.needs_fields = needs_fields;
  window.needs_motion = needs_fields && needs_motion;
  window.preparing = preparing && requested;
  window.upstream_ns = 0;
  window.output = output;
  window.fg_owner = fg_owner;
  window.started_ns = now_ns;
  // An observation-only graph has no SR history. Preserve its validated
  // depth orientation when a reader switches to flow or back.
  const bool changed = window.dispatch != (requested ? dispatch : nullptr) || window.retire != (requested ? retire : nullptr);
  const auto advance = [&](internal::Stream*& active, bool seen, std::unique_ptr<internal::Stream>& released) {
    const bool observer_only = active && active->audit && !active->retire;
    if (!seen || !same_window || engine != window.counts.engine || (changed && !observer_only)) {
      released.reset(std::exchange(active, nullptr));
      // The SDK stream retires independently of the graph. Switching SR off
      // must not discard a continuing NR/FG reader's motion or depth learning.
      if (released && released->audit && seen && same_window && engine == window.counts.engine) {
        active = new (std::nothrow) internal::Stream{};
        if (active) {
          active->audit = std::move(released->audit);
          active->camera = std::move(released->camera);
          active->phase_flipped = released->phase_flipped;
          active->fields.frame = released->fields.frame;
          active->qpc = released->qpc;
        }
      }
    }
    // EndStretch: only a draw consuming this frame's original may publish
    // its replacement. A missed stretch leaves the game in charge.
    if (active && active->stretch) {
      active->stretch.reset();
      if (!active->committed) ++window.counts.undelivered;
    }
  };
  advance(window.stream, window.seen, released);
  advance(window.camera_stream, window.camera_seen, released_camera);
  if (released || released_camera) window.counts.audit_active = window.stream || window.camera_stream;
  window.counts.engine = engine;
  ++window.generation;
  window.scene_generation = scene_generation;
  window.context = context;
  window.sequence = sequence + 1;
  window.epoch = epoch;
  window.seen = window.camera_seen = window.camera_selected = false;
  window.temporal_qualified = window.camera_qualified = false;
  window.dispatch = (requested ? dispatch : nullptr);
  window.retire = (requested ? retire : nullptr);
}

// A direct SDK result or a confirmed full copy identifies this output.
// A shared immediate context alone does not associate an offscreen pass.
inline void ObserveUpstream(const ID3D11DeviceContext* native, Source source, ID3D11Resource* target) noexcept {
  if (!native || !target || source == Source::TEMPORAL || !enabled.load(std::memory_order_relaxed) || !scene_feed::Enabled()) return;
  auto& window = internal::window;
  uint64_t generation = 0;
  {
    std::shared_lock lock(window.mutex);
    // Provider contexts retain borrowed identities, never a dereferenceable
    // immediate context. The producer has already resolved its proxy.
    if (window.context != native || !window.dispatch || !window.output || window.started_ns <= 0 || !window.Current()) return;
    generation = window.generation;
  }
  const auto now = output_framerate::NowNs();
  const auto color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(target));
  const auto owner = color ? output_framerate::FindPresentOutput(0, color) : output_framerate::OutputIdentity{};
  std::unique_lock lock(window.mutex);
  if (window.generation != generation || !window.Current() || now <= window.started_ns
      || owner != window.output) return;
  window.upstream_ns = now;
}

// Only ObserveUpstream establishes an SDK delivery on this output. The
// presenting owner obtains our own direct and GPU commits from Read and Poll.
inline bool TemporalActivity(ID3D11DeviceContext* context, uint64_t sequence, uint64_t epoch,
                             const output_framerate::OutputIdentity& output) noexcept {
  auto& window = internal::window;
  std::shared_lock lock(window.mutex);
  return context && window.context == context && window.sequence == sequence && window.epoch == epoch
      && window.output == output && window.Current() && window.upstream_ns > window.started_ns;
}

enum class PairCamera { NONE, STREAMLINE };

// Capturing textures is weaker than proving a usable pair. In particular an
// ordered intermediate may only have one validated field, and a second view
// cannot complete the missing field of the first view.
template <typename Capture>
inline bool CompletePair(const Capture& capture, uint32_t width, uint32_t height, bool exact_view,
                         bool need_nr, PairCamera requirement, int64_t begin_ns, bool motion_jittered = false) noexcept {
  const auto& contract = capture.contract;
  const auto& camera = capture.streamline_camera;
  if (requirement == PairCamera::STREAMLINE && (capture.dx11_ordered_sr_output || !camera || !camera->confirmed || camera->pending_write
      || !camera->constants || camera->constants->reset || camera->configuration != capture.sr_configuration
      || camera->captured_ns <= begin_ns || camera->captured_ns > capture.captured_ns
      || camera->constants->jitter_x != contract.jitter_x || camera->constants->jitter_y != contract.jitter_y)) return false;
  // A phase-free SDK field does not require the raster offset. Only the
  // Streamline camera and vectors awaiting normalization need that evidence.
  const bool need_phase = motion_jittered || requirement == PairCamera::STREAMLINE;
  return exact_view && capture.dx11_full_sr_output && capture.output_width == width && capture.output_height == height
      && (!need_nr || !capture.standalone_only) && !contract.frame_reset
      && capture.motion11 && capture.depth11 && capture.native_motion_source && capture.native_depth_source
      && (!capture.dx11_ordered_sr_output || (capture.dx11_ordered_motion && capture.dx11_ordered_depth))
      && contract.input_width && contract.input_height
      && (!need_phase || (contract.has_jitter && std::abs(contract.jitter_x) <= 1.f && std::abs(contract.jitter_y) <= 1.f))
      && std::isfinite(contract.motion_scale_x) && std::isfinite(contract.motion_scale_y)
      && contract.motion_scale_x != 0.f && contract.motion_scale_y != 0.f;
}

enum class DisplayStatus { UNRELATED, UNAVAILABLE, READY };

// An inferred pass can be displaced after its immediate-context dispatch.
// Reject its fields and reseed history, while preserving submitted GPU work,
// including late receipts and the lifetime of the SDK stream.
inline DisplayStatus QualifyDisplay(ID3D11DeviceContext* context, uint64_t sequence, uint64_t epoch,
                                    const output_framerate::OutputIdentity& output,
                                    const feed::discovery::DisplayProof& proof) noexcept {
  auto& window = internal::window;
  std::unique_ptr<feed::MotionAudit> retired_audit, retired_camera_audit;
  ue4::Fields retired_fields, retired_camera_fields;
  std::unique_lock lock(window.mutex);
  if (!context || !window.Current() || window.context != context || window.sequence != sequence || window.epoch != epoch
      || window.output != output) return DisplayStatus::UNRELATED;
  const auto qualify = [&](internal::Stream* active, bool seen, std::unique_ptr<feed::MotionAudit>& retired_audit,
                           ue4::Fields& retired_fields) {
    if (!seen || !active) return false;
    auto& stream = *active;
    const auto& fields = stream.fields;
    const auto scale_pass = stream.camera_event ? proof.camera_event : proof.scale_pass;
    // An established UE4 permutation is independently certified at the pass.
    const bool display = proof.frame.sequence == sequence && proof.frame.epoch == epoch;
    if (fields.frame.sequence == sequence && fields.frame.epoch == epoch
        && (stream.scale_draw ? fields.pass_index && fields.pass_index == scale_pass && display
                              : (!stream.audit && !fields.layout) || proof.Matches(fields))) return true;
    // Preserve learning for a displayed pass still awaiting usable guides.
    if (stream.audit && !fields.frame.sequence && (stream.camera_event ? scale_pass != 0 : proof.confirmed) && display) {
      return false;
    }
    stream.receipts.RejectDisplay(sequence, epoch);
    stream.reset = true;
    stream.continuous = false;
    stream.motion_pending = internal::MotionRead::NONE;
    stream.gate.Skip();
    stream.camera.Reset();
    stream.phase_flipped.reset();
    retired_audit = std::move(stream.audit);
    retired_fields = std::exchange(stream.fields, {});
    return false;
  };
  const bool temporal = qualify(window.stream, window.seen, retired_audit, retired_fields);
  const bool camera = qualify(window.camera_stream, window.camera_seen, retired_camera_audit, retired_camera_fields);
  window.temporal_qualified = temporal;
  window.camera_qualified = camera;
  if (!temporal && retired_audit && !camera) window.counts.audit_active = false;
  const auto fields = [](const internal::Stream* stream) {
    return stream ? int(bool(stream->fields.motion)) + int(bool(stream->fields.depth)) : 0;
  };
  // A real delivery belongs to the shared output. Otherwise choose the
  // usable current fields; the existing CompleteUnity/CompleteDepth paths
  // can still independently supply what the selected producer lacks.
  window.camera_selected = camera && (!temporal || window.camera_stream->committed
      || (!window.stream->committed && fields(window.camera_stream) > fields(window.stream)));
  return camera || temporal ? DisplayStatus::READY : DisplayStatus::UNAVAILABLE;
}

// The graph owns the private depth until its next application frame.
// A real game/SDK field, including one decoded at a temporal pass, wins.
// A camera marker without a delivered replacement still supplies motion.
inline bool CompleteUnity(ID3D11DeviceContext* context, const feed::discovery::DisplayProof& proof,
                          std::optional<ue4::Fields>& fields) noexcept {
  if (!context || !proof.unity_motion || (fields && fields->motion) || !scene_feed::Enabled()) return false;
  const auto& frame = proof.frame;
  if (fields && (fields->frame.epoch != frame.epoch || fields->frame.sequence != frame.sequence)) return false;
  auto& graph = feed::discovery::window;
  std::lock_guard lock(graph.mutex);
  if (!graph.tracker || !graph.tracker->finished || graph.tracker->frame.sequence != frame.sequence
      || graph.tracker->frame.epoch != frame.epoch || !graph.tracker->proof.unity_motion) return false;
  auto* source = graph.tracker->unity.get();
  if (!source || (fields && (fields->width != source->color.source.width
                             || fields->height != source->color.source.height))) return false;
  if (!source->audit) {
    try {
      source->audit = std::make_shared<feed::MotionAudit>();
    } catch (...) {
      return false;
    }
  }
  feed::AuditedMotion sample;
  if (!source->audit->ObserveScene(context, frame, *source, &sample)
      || !sample.motion || !sample.coverage) return false;
  if (!fields) {
    fields.emplace();
    fields->frame = frame;
    fields->width = sample.width;
    fields->height = sample.height;
    fields->jitter_known = false;
  }
  fields->motion = std::move(sample.motion);
  fields->coverage = std::move(sample.coverage);
  fields->discovered_motion = true;
#if defined(NR_NEXUS_DEV_CONTROL)
  fields->motion_id = 0;
  fields->rules.decode = sample.decoder;
#endif
  return true;
}

// The two audit entry points share the discovery window. A completed
// comparison affects future picks. It never invalidates an unrelated
// plane or prevents a current game/SDK field from being used.
inline void LiveFeedback(feed::discovery::Tracker& tracker, feed::MotionAudit& audit) noexcept {
  bridge::MotionFeedback result;
  if (!audit.TakeFeedback(result)) return;
  auto& graph = tracker.scene;
  const auto sequence = result.sequence ? result.sequence : tracker.frame.sequence;
  if (result.key) graph.feedback.Observe(result.key, false, sequence);
  if (result.other_rejected) graph.feedback.Observe(result.other_rejected, false, sequence);
  if (result.accepted_motion) {
    tracker.measured_motion_key = (audit.Measured(result.accepted_motion) ? result.accepted_motion : 0);
    graph.feedback.Observe(result.accepted_motion, true, sequence);
    if (tracker.finished && tracker.proof.other_motion == result.accepted_motion) {
      tracker.velocity.main = result.accepted_motion;
      tracker.velocity.other = 0;
    }
  }
  if (result.standing_motion) graph.Stands(result.standing_motion, tracker.frame.sequence);
  if (result.accepted_depth) {
    graph.feedback.Depth(result.accepted_depth, sequence);
    // Present comparisons run after CloseStats. A winning probe can
    // therefore arm the very next frame, without a warm-up gap.
    if (tracker.finished && tracker.proof.other_depth == result.accepted_depth) {
      tracker.depth_source.Expect(result.accepted_depth);
      tracker.next_depth = 0;
    }
  }
}

inline feed::discovery::LiveField LiveDepth(ID3D11DeviceContext* context, feed::discovery::DepthSource& source,
                                             uint64_t id) noexcept {
  auto field = source.Field(id);
  if (!field || (field.surface.samples <= 1 && field.surface.depth_encoding == feed::DepthEncoding::DEVICE)) return field;
  // The audit reads scalar device depth. Resolve MSAA or packed scene
  // alpha once and let Present reuse the same normalized plane.
  auto& image = source.image;
  if (!feed::MotionAudit::DecodeDepth(context, image)) return {};
  feed::ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  field.image = image.normalized;
  if (FAILED(device->CreateShaderResourceView(field.image.Get(), nullptr, field.view.ReleaseAndGetAddressOf()))) return {};
  field.reversed = scene_depth::NORMALIZED_INVERTED;
  field.surface.samples = 1;
  field.surface.kind = feed::Kind::DEPTH;
  field.surface.depth_encoding = feed::DepthEncoding::DEVICE;
  field.surface.format = field.surface.storage = DXGI_FORMAT_R32_FLOAT;
  field.surface.width = image.output_width;
  field.surface.height = image.output_height;
  field.active = {field.surface.width, field.surface.height};
  return field;
}

// live.cpp PrepareLocked audits the source camera picture or, when there
// is no camera event, the application's displayed image. Only the latter
// needs this path. No time-domain pass is implied by these candidates.
inline bool CompleteLive(ID3D11DeviceContext* context, ID3D11Texture2D* displayed,
                         const feed::discovery::DisplayProof& proof, std::optional<ue4::Fields>& fields,
                         bool need_motion, bool need_depth) noexcept {
  const bool vectors = need_motion && proof.motion && (!fields || !fields->motion);
  const bool compare_depth = need_depth && (!fields || !fields->depth) && proof.independent_depth && proof.other_depth;
  if (!context || !displayed || (!need_motion && !need_depth) || !scene_feed::Enabled()) return false;
  auto& window = feed::discovery::window;
  std::lock_guard lock(window.mutex);
  if (!window.tracker || !window.tracker->finished) return false;
  auto& tracker = *window.tracker;
  const auto& frame = tracker.frame;
  if (frame.sequence != proof.frame.sequence || frame.epoch != proof.frame.epoch) return false;
  auto& source = tracker.velocity;
  const auto idle = [&]() {
    // A completed alternate can still win after its capture burst ends.
    // Retire the observation without submitting a new color or guide copy.
    if (source.audit && source.audit->CollectPending(context)) LiveFeedback(tracker, *source.audit);
    return false;
  };
  const bool submitted = tracker.audited && tracker.audited == proof.motion && proof.confirmed;
  if ((!vectors || submitted) && !compare_depth) return idle();

  feed::discovery::LivePairs live;
  if (vectors && !submitted) {
    live.motion = source.Field(context, proof.motion);
    live.other_motion = source.Field(context, proof.other_motion);
    if (!live.motion && live.other_motion) std::swap(live.motion, live.other_motion);
  }
  auto& depth = tracker.SelectedDepth();
  if (proof.independent_depth) live.depth = LiveDepth(context, depth, proof.independent_depth);
  if (compare_depth && tracker.probe_depth) live.other_depth = LiveDepth(context, *tracker.probe_depth, proof.other_depth);
  if (!live.motion && !(live.depth && live.other_depth)) return idle();

  D3D11_TEXTURE2D_DESC desc{};
  displayed->GetDesc(&desc);
  const auto typed = reshade::api::format_to_default_typed(static_cast<reshade::api::format>(desc.Format));
  const feed::Surface surface{.id = feed::internal::SurfaceId(displayed), .width = desc.Width, .height = desc.Height,
                              .format = static_cast<DXGI_FORMAT>(typed), .storage = desc.Format, .kind = feed::Kind::COLOR,
                              .samples = desc.SampleDesc.Count};
  const auto color = feed::discovery::ReadPlane(context, surface, displayed, source.color);
  if (!color) return idle();
  if (!source.audit) {
    try {
      source.audit = std::make_shared<feed::MotionAudit>();
    } catch (const std::bad_alloc&) {
      return false;
    }
  }
  feed::SceneCameraEvidence camera;
  if (fields && fields->jitter_known) {
    // Current-only velocity encodings can be corrected on a cut. A
    // displacement between raster phases still needs both observations.
    camera.current_phase_known = true;
    camera.continuous = camera.phase_known = fields->previous_jitter_known;
    camera.jitter_x = fields->jitter_x;
    camera.jitter_y = fields->jitter_y;
    camera.previous_jitter_x = fields->previous_jitter_x;
    camera.previous_jitter_y = fields->previous_jitter_y;
  }
  if (live.depth && live.motion) {
    auto& image = depth.image;
    if (!image.camera && image.sample.values) image.sample.Read(context, image.camera);
    float coefficients[11];
    // The raw SRV's transform is converted in ObserveLive. An MSAA
    // resolve has already converted its depth, so mirror the pose here.
    const bool stored = image.samples.Count == 1 || scene_depth::RawInverted(image.reversed);
    if (image.AdvanceCamera(source.camera, image.camera, stored, frame.sequence, coefficients)) {
      camera.camera_pair = true;
      std::copy_n(coefficients, camera.clip_to_previous.size(), camera.clip_to_previous.begin());
    }
  }
  feed::AuditedMotion sample;
  const bool decoded = source.audit->ObserveLive(context, frame, color, live, &sample, &camera,
                                                 fields ? fields->width : 0, fields ? fields->height : 0);
  LiveFeedback(tracker, *source.audit);
  if (sample.depth && sample.depth_orientation_known && !sample.depth_flipped && !depth.image.decoded) {
    depth.image.audited = std::move(sample.depth);
    depth.image.audited_width = sample.width;
    depth.image.audited_height = sample.height;
  }
  if (!decoded || !vectors || !sample.motion || !sample.coverage) return false;
  if (!fields) {
    fields.emplace();
    fields->frame = frame;
    fields->width = sample.width;
    fields->height = sample.height;
    fields->jitter_known = false;
  }
  fields->motion = std::move(sample.motion);
  fields->coverage = std::move(sample.coverage);
  fields->discovered_motion = !sample.camera_fill;
#if defined(NR_NEXUS_DEV_CONTROL)
  fields->motion_id = sample.motion_id;
  fields->rules.object_input = sample.object_input;
  fields->rules.decode = sample.decoder;
#endif
  return true;
}

// Independent depth neither identifies a TAA pass nor grants a color write.
inline bool CompleteDepth(ID3D11DeviceContext* context, const feed::discovery::DisplayProof& proof,
                          std::optional<ue4::Fields>& fields, feed::discovery::DepthProjection* projection = nullptr,
                          bool relearn_camera = false, bool align_to_fields = false, bool* reconstructed = nullptr) noexcept {
  if (reconstructed) *reconstructed = false;
  if (!context || !proof.independent_depth || (fields && fields->depth)) return false;
  auto& window = internal::window;
  const auto& frame = proof.frame;
  bool recover = false;
  uint64_t generation;
  {
    std::shared_lock lock(window.mutex);
    if (!window.Current() || window.context != context || !window.needs_fields
        || window.sequence != frame.sequence || window.epoch != frame.epoch) return false;
    recover = reconstructed && window.needs_motion && (!fields || !fields->motion);
    generation = window.generation;
  }
  auto& graph = feed::discovery::window;
  feed::ComPtr<ID3D11Texture2D> normalized, motion, coverage;
  uint32_t width, height;
  {
    std::lock_guard lock(graph.mutex);
    if (!graph.tracker || !graph.tracker->finished || graph.tracker->SelectedDepth().owner != context
        || graph.tracker->proof.independent_depth != proof.independent_depth
        || graph.tracker->frame.sequence != frame.sequence || graph.tracker->frame.epoch != frame.epoch
        || graph.tracker->frame.width != frame.width || graph.tracker->frame.height != frame.height) return false;
    auto& image = graph.tracker->SelectedDepth().image;
    width = align_to_fields && fields && fields->width ? fields->width : (std::min)(image.active.width, frame.width);
    height = align_to_fields && fields && fields->height ? fields->height : (std::min)(image.active.height, frame.height);
    if (fields && (fields->frame.sequence != frame.sequence || fields->frame.epoch != frame.epoch
                   || fields->frame.width != frame.width || fields->frame.height != frame.height
                   || (fields->depth_id && fields->depth_id != proof.independent_depth))) return false;
    auto& vertex = graph.tracker->SelectedDepth().vertex;
    auto* camera = recover ? vertex.get() : nullptr;
    if (!camera && image.audited && image.audited_width == width && image.audited_height == height) {
      normalized = image.audited;
    } else {
      if (!feed::MotionAudit::DecodeDepth(context, image, width, height, camera, frame.sequence)) return false;
      normalized = image.normalized;
    }
    if (camera && camera->published == frame.sequence) {
      motion = camera->motion;
      coverage = camera->coverage;
    }
    if (projection) *projection = {image.camera, scene_depth::RawInverted(image.reversed), image.sample};
    if (relearn_camera && vertex) vertex->looks.Relearn();
  }
  std::unique_lock lock(window.mutex);
  if (!window.Current() || window.generation != generation || window.context != context
      || window.sequence != frame.sequence || window.epoch != frame.epoch) return false;
  if (!fields) {
    fields.emplace();
    fields->frame = frame;
    fields->width = width;
    fields->height = height;
    fields->jitter_known = false;
  }
  fields->depth_id = proof.independent_depth;
  fields->depth = std::move(normalized);
  if (motion && coverage && reconstructed) {
    fields->motion = std::move(motion);
    fields->coverage = std::move(coverage);
    fields->discovered_motion = false;
    *reconstructed = true;
  }
  ++window.counts.depth_deliveries;
  return true;
}

// The decoder reuses its textures. Order the consumer on this immediate
// context before arming the next frame, or make an owned copy for later use.
inline std::optional<ue4::Fields> Read(ID3D11DeviceContext* context, uint64_t sequence, uint64_t epoch,
                                      bool* committed = nullptr, bool* continuous = nullptr) noexcept {
  if (committed) {
    *committed = false;
  }
  if (continuous) {
    *continuous = false;
  }
  auto& window = internal::window;
  std::unique_ptr<internal::Stream> stream;
  std::unique_lock lock(window.mutex);
  if (!context || !window.Current() || window.context != context || window.sequence != sequence || window.epoch != epoch
      || !window.SelectedSeen() || !window.Selected()) return std::nullopt;
  using internal::MotionRead;
  const auto action = std::exchange(window.Selected()->motion_pending, MotionRead::NONE);
  if (action == MotionRead::PHASE) {
    const auto generation = window.generation;
    stream.reset(std::exchange(window.Selected(), nullptr));
    lock.unlock();
    // The current dispatch already checked b1 before reconstructing velocities.
    // Pending telemetry cannot certify a camera or veto the phase-free field.
    bool pending = false, game_only = false;
    const bool verified = stream->decoder.VerifyMotion(context, stream->fields, &pending, &game_only);
    if (game_only) {
      stream->fields.discovered_motion = true;
      stream->continuous = true;
    } else if (!verified && !pending) {
      stream->fields.DropMotion();
    }
    lock.lock();
    if (window.generation != generation || !window.Current()) return std::nullopt;
#if defined(NR_NEXUS_DEV_CONTROL)
    stream->decoder.RecordPhase(window.counts.ue4_phase, verified);
#endif
    window.Selected() = stream.release();
  } else if (action == MotionRead::COVERAGE) {
    const auto generation = window.generation;
    stream.reset(std::exchange(window.Selected(), nullptr));
    lock.unlock();
    // The GPU mask is already bound. An optional count only refines
    // provenance or reports a completely empty field on this base.
    const auto receipt = stream->audit->Poll(context, sequence, epoch);
    lock.lock();
    if (window.generation != generation || !window.Current()) return std::nullopt;
    auto& counts = window.counts;
    ++counts.motion_checks;
    auto& fields = stream->fields;
    if (receipt && receipt->frame.epoch == epoch && receipt->frame.sequence == sequence
        && receipt->width == fields.width && receipt->height == fields.height) {
      ++counts.motion_receipts;
      counts.native_pixels = receipt->native_pixels;
      counts.reconstructed_pixels = receipt->reconstructed_pixels;
      counts.unknown_pixels = receipt->unknown_pixels;
      counts.partial_motion = receipt->unknown_pixels != 0;
      if (!receipt->native_pixels && !receipt->reconstructed_pixels) {
        fields.DropMotion();
      }
      fields.discovered_motion = fields.motion && receipt->discovered_motion;
    }
    window.Selected() = stream.release();
  }
  // A direct decode delivers the same GPU mask without a CPU pixel count.
  if ((action == MotionRead::COVERAGE || action == MotionRead::READY) && window.Selected()->fields.motion) {
    ++window.counts.motion_deliveries;
  }
  if (window.Selected()->audit && !window.Selected()->fields.motion && !window.Selected()->fields.depth) return std::nullopt;
  if (committed) {
    *committed = window.Selected()->committed;
  }
  if (continuous) {
    *continuous = window.Selected()->continuous;
  }
  auto fields = window.Selected()->fields;
  const auto* other = window.camera_selected ? window.stream : window.camera_stream;
  const bool qualified = window.camera_selected ? window.temporal_qualified : window.camera_qualified;
  if (qualified && other) {
    const bool had_motion = !!fields.motion;
    internal::CompleteCurrentGuides(fields, other->fields);
    if (continuous && !had_motion && fields.motion) *continuous = other->continuous;
  }
  return fields;
}

// Only this receipt confirms the GPU-selected writer. Read() reports direct
// CPU-approved commits, so a late GPU result cannot be counted on both paths.
inline std::optional<Receipt> Poll(ID3D11DeviceContext* context, uint64_t epoch, uint64_t deciding_sequence = 0,
                                  const output_framerate::OutputIdentity& deciding_output = {}) noexcept {
  auto& window = internal::window;
  std::unique_ptr<internal::Stream> stream;
  uint64_t generation = 0;
  {
    std::unique_lock lock(window.mutex);
    if (!context || !window.Current() || context != window.context || epoch != window.epoch || !window.stream) return std::nullopt;
    if (window.sequence != deciding_sequence || window.output != deciding_output) deciding_sequence = 0;
    stream.reset(std::exchange(window.stream, nullptr));
    generation = window.generation;
  }
  const auto receipt = stream->receipts.Poll(context, deciding_sequence, epoch);
  std::unique_lock lock(window.mutex);
  if (window.generation != generation || !window.Current()) return std::nullopt;
  if (receipt) {
    if (receipt->committed) {
      window.counts.Delivered(*receipt);
    } else {
      if (receipt->sequence >= stream->last_reset) stream->reset = true;
      ++window.counts.undelivered;
      if (receipt->valid) {
        ++window.counts.original;
      } else {
        ++window.counts.invalid_receipts;
      }
    }
  }
  window.stream = stream.release();
  return receipt;
}

// live.cpp, OnScaleDraw11. The Unity draw samples a smaller picture,
// not a temporal history. Work in that picture's coordinates and let
// the game apply its own UV transform, transfer function and UI.
inline bool ScaleFields(ID3D11DeviceContext* context, const feed::Pass& pass, internal::Stream& stream,
                        ue4::Fields& fields) noexcept {
  auto& graph = feed::discovery::window;
  std::lock_guard lock(graph.mutex);
  if (!graph.tracker || graph.active.load(std::memory_order_relaxed) != context
      || graph.tracker->finished || graph.tracker->frame.sequence != pass.frame.sequence
      || graph.tracker->frame.epoch != pass.frame.epoch) return false;
  auto* source = graph.tracker->unity.get();
  if (!source || !pass.index || pass.index != (pass.graph.camera_event ? source->camera_event : source->scale_pass)) return false;
  auto& depth = graph.tracker->depth_source;
  fields.pass_index = pass.index;
  fields.output_id = pass.outputs[0].id;
  fields.color_id = pass.inputs[pass.graph.color].id;
  fields.depth_id = source->scale_depth;
  fields.jitter_known = false;
  stream.motion_pending = internal::MotionRead::NONE;
  if (!fields.motion && source->paired) {
    feed::AuditedMotion sample;
    if (stream.audit->ObserveScene(context, pass.frame, *source, &sample)
        && sample.motion && sample.coverage) {
      fields.motion = std::move(sample.motion);
      fields.coverage = std::move(sample.coverage);
      fields.discovered_motion = true;
#if defined(NR_NEXUS_DEV_CONTROL)
      fields.rules.decode = sample.decoder;
#endif
    }
  }
  auto* vertex = !fields.motion ? depth.vertex.get() : nullptr;
  if (fields.depth_id && feed::MotionAudit::DecodeDepth(context, depth.image, fields.width, fields.height,
                                                        vertex, pass.frame.sequence)) {
    fields.depth = depth.image.normalized;
    if (vertex && vertex->published == pass.frame.sequence) {
      fields.motion = vertex->motion;
      fields.coverage = vertex->coverage;
    }
  }
  stream.continuous = !!fields.motion;
  return true;
}


inline bool OnPass(ID3D11DeviceContext* context, const feed::Pass& pass, const feed::Resources& resources) noexcept {
  const bool known = pass.compute && ue4::Program(pass) != feed::Ue4Program::NONE;
  const bool scale = pass.graph.scale_draw || pass.graph.camera_event;
  const bool stretch = pass.graph.stretch_input < pass.input_count;
  const bool camera_route = pass.graph.camera_event || pass.graph.camera_redirect;
  if (!context || (!known && !pass.graph.accepted && !stretch && !scale)) {
    return false;
  }
  auto& window = internal::window;
  auto& active = camera_route ? window.camera_stream : window.stream;
  auto& seen = camera_route ? window.camera_seen : window.seen;
  std::unique_ptr<internal::Stream> stream;
  ue4::Fields fields;
  DispatchFnDx11 dispatch = nullptr;
  RetireFn retire = nullptr;
  output_framerate::OutputIdentity output;
  FgOwnerFn fg_owner = nullptr;
  const ue4::PassLayout layout(pass);
  bool engine_layout = false, preparing = false;
  bool needs_motion = false;
  bool reset_picture = false;
  uint64_t generation = 0, scene_generation = 0;
  const auto current_output = [&] {
    // The owner inspects live SDK state. Do not hold the observer lock
    // while asking it, either before evaluation or before publication.
    return enabled.load(std::memory_order_relaxed) && scene_feed::Enabled() && scene_generation == scene_feed::Generation()
        && (!output || (output.generation == pass.frame.epoch && output_framerate::IsCurrentOutput(output)
                        && !(fg_owner ? fg_owner(output) : output_framerate::NativeMode(output).value_or(0) != 0)));
  };
  // Only recheck the view on a collision or failed decode. The same UE4
  // shader also runs on subviews with a separate history and output UAV.
  const auto other_view = [&](const internal::Stream* current) noexcept {
    if (!known || !engine_layout || !current || current->audit || current->fields.layout
        || current->fields.output_id == pass.outputs[0].id) return false;
    ue4::Fields view, inputs;
    return !ue4::ReadView(layout, resources, &view, &inputs) && !inputs.game_reset;
  };
  {
    std::unique_lock lock(window.mutex);
    if (!window.Current() || window.context != context || window.epoch != pass.frame.epoch || window.sequence != pass.frame.sequence) {
      return false;
    }
    const bool upstream = window.blocked || window.upstream_ns != 0;
    const auto* other = camera_route ? window.stream : window.camera_stream;
    const bool other_delivered = other && other->committed && other->fields.frame.sequence == pass.frame.sequence
        && other->fields.frame.epoch == pass.frame.epoch;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (pass.graph.camera_event) ++window.counts.unity_events;
#endif
    // A competing SDK output forbids another writer, not the camera's
    // own depth and motion or their history for the next frame.
    if (scale && (seen || (!pass.graph.camera_event && (upstream || !window.dispatch)))) return false;
    if (stretch && !scale) {
      // The original TAA wrote its own history and never saw the SDK
      // image. Its downstream draw receives that image only when it runs.
      if (upstream || other_delivered || !active || !active->stretch || !pass.draw.count) return false;
      if (active->camera_event != pass.graph.camera_redirect
          || (pass.graph.camera_redirect && active->fields.color_id != pass.graph.camera_source)) return false;
      generation = window.generation;
      scene_generation = window.scene_generation;
      output = window.output;
      fg_owner = window.fg_owner;
      stream.reset(std::exchange(active, nullptr));
      lock.unlock();
      const bool committed = current_output()
                             && stream->picture.Commit(context, pass, resources, stream->scratch.Get());
      lock.lock();
      if (window.generation == generation && window.Current()) {
        if (committed && !stream->committed) {
          // Additional reads of the same image share the replacement.
          window.counts.Delivered(*stream->stretch);
#if defined(NR_NEXUS_DEV_CONTROL)
          if (camera_route) ++window.counts.unity_commits;
#endif
          stream->reset = false;
          stream->committed = true;
        }
        active = stream.release();
      }
      return committed;
    }
    if (upstream && !window.needs_fields) return false;
    const auto& engine = window.counts.engine;
    engine_layout = layout.matches && (pass.ue4_program != feed::Ue4Program::NONE || !engine.ContradictsUe4());
    if (!engine_layout && !pass.graph.accepted && !scale) return false;
    needs_motion = window.needs_motion || (!upstream && window.dispatch);
    preparing = window.preparing;
    if (!known && engine_layout) ++window.counts.engine_matches;
    ++window.counts.matches;
    if (seen && other_view(active)) return false;
    stream.reset(std::exchange(active, nullptr));
    if (seen) {
      ++window.counts.ambiguous;
      ++window.generation;
      return false;
    }
    seen = true;
    generation = window.generation;
    scene_generation = window.scene_generation;
    if (scale) {
      fields.frame = pass.frame;
      fields.width = pass.graph.width;
      fields.height = pass.graph.height;
      // AfterEverything follows the delivered TAA on the same immediate
      // context. Reuse its normalized game motion and mask before starting
      // another image audit. The camera still owns its depth and history.
      if (pass.graph.camera_event && other_delivered && other->fields.discovered_motion && other->fields.coverage) {
        internal::CompleteCurrentGuides(fields, other->fields, true);
      }
    }
    const bool identified = engine.id == scene_feed::engine::Id::UNREAL && !engine.ambiguous
        && engine.confidence == scene_feed::engine::Confidence::eKnown && engine.modules_complete;
    dispatch = (!upstream && !other_delivered && (!engine_layout || known || identified) ? window.dispatch : nullptr);
    retire = window.retire;
    output = window.output;
    fg_owner = window.fg_owner;
  }
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
  const bool use_audit = !engine_layout;
  if (!stream || stream->scale_draw != scale || stream->camera_event != pass.graph.camera_event
      || static_cast<bool>(stream->audit) != use_audit || (stream->fields.frame.sequence &&
      (stream->fields.frame.width != pass.frame.width || stream->fields.frame.height != pass.frame.height))) {
    stream.reset(new (std::nothrow) internal::Stream{});
  }
  if (!stream) return false;
  stream->scale_draw = scale;
  stream->camera_event = pass.graph.camera_event;
  if (use_audit && !stream->audit) stream->audit.reset(new (std::nothrow) feed::MotionAudit{});
  if (use_audit && !stream->audit) return false;
  if (scale) {
    if (!ScaleFields(context, pass, *stream, fields)) return false;
    // Fill remaining gaps even when the earlier pass did not deliver SR.
    if (camera_route) {
      std::shared_lock lock(window.mutex);
      if (window.generation == generation && window.Current() && window.stream) {
        internal::CompleteCurrentGuides(fields, window.stream->fields);
      }
      stream->continuous = !!fields.motion;
      reset_picture = fields.game_reset;
    }
  } else if (use_audit) {
    auto& audit = *stream->audit;
    feed::AuditedMotion candidate;
    feed::SceneCameraEvidence camera;
    feed::discovery::DepthImage attachment;
    feed::discovery::LivePairs live;
    uint64_t selected = 0;
    {
      // The same pre-clear snapshot and region are available to both
      // the immediate decode and Present. Never retain the game's DSV.
      auto& graph = feed::discovery::window;
      std::lock_guard lock(graph.mutex);
      if (graph.tracker && graph.active.load(std::memory_order_relaxed) == context && !graph.tracker->finished) {
        auto& tracker = *graph.tracker;
        auto& source = tracker.depth_source;
        if (needs_motion && pass.graph.depth == UINT32_MAX) selected = source.AtTemporalPass(context, 0);
        const auto& image = source.image;
        live.depth.key = selected ? selected : pass.graph.depth < pass.input_count ? pass.inputs[pass.graph.depth].id : 0;
        if (pass.graph.motion < pass.input_count) {
          live.motion.key = feed::internal::MotionIdentity(pass)[0];
        }
        if (auto& probe = tracker.probe_depth; probe && probe->Selected() != live.depth.key) {
          live.other_depth = LiveDepth(context, *probe, probe->AtTemporalPass(context, 0));
        }
        if (needs_motion) {
          auto& vectors = tracker.velocity;
          live.other_motion = vectors.Field(context, vectors.other == live.motion.key ? vectors.main : vectors.other);
        }
        if (selected && image.samples.Count == 1 && image.encoding == feed::DepthEncoding::DEVICE) {
          attachment.plane = image.plane;
          attachment.active = image.active;
          attachment.reversed = image.reversed;
        }
      }
    }
    const auto reversed = attachment.plane ? attachment.reversed : pass.graph.reversed;
    const auto observe = [&](bool known_orientation, bool flipped) noexcept {
      if (stream->phase_flipped && (!known_orientation || *stream->phase_flipped != flipped)) {
        stream->camera.Reset();
      }
      camera = stream->camera.Observe(pass, resources, context, attachment.reversed);
      return camera;
    };
    const bool proven = audit.Observe(context, pass, resources, &candidate, reversed, true, observe, needs_motion,
                                      nullptr, &attachment, &live);
    {
      auto& graph = feed::discovery::window;
      std::lock_guard lock(graph.mutex);
      if (graph.tracker && graph.active.load(std::memory_order_relaxed) == context) {
        graph.tracker->audited = candidate.sample_observed ? live.motion.key : 0;
        LiveFeedback(*graph.tracker, audit);
      }
    }
    const std::optional<bool> orientation = candidate.phase_orientation_known
        ? std::optional<bool>(candidate.phase_flipped) : std::nullopt;
    if (!candidate.sample_observed) {
      stream->camera.Reset();
      camera = {};
    }
    // History continuity controls the temporal writer. The audited GPU
    // vectors describe this frame even without a CPU camera observation.
    reset_picture = !camera.image_history || stream->phase_flipped != orientation
                    || stream->fields.frame.sequence + 1 != pass.frame.sequence;
    stream->continuous = candidate.motion && candidate.coverage;
    stream->phase_flipped = orientation;
    // The same dispatch supplies the validity mask for both native
    // velocities and empty locations completed by the scene camera.
    fields.jitter_known = false;
    stream->motion_pending = internal::MotionRead::NONE;
    if (candidate.sample_observed) {
      fields.frame = candidate.frame;
      fields.pass_index = pass.index;
      fields.color_id = pass.inputs[pass.graph.color].id;
      fields.history_id = pass.inputs[pass.graph.history].id;
      fields.output_id = pass.outputs[pass.graph.output].id;
      fields.layout = pass.graph.layout;
      fields.shader_generation = pass.shader.generation;
      fields.width = candidate.width;
      fields.height = candidate.height;
      if (candidate.depth_orientation_known) {
        fields.depth = std::move(candidate.depth);
        if (attachment.plane) fields.depth_id = selected;
        else if (pass.graph.depth < pass.input_count) fields.depth_id = pass.inputs[pass.graph.depth].id;
      }
      if ((camera.current_phase_known || camera.phase_known) && orientation) {
        fields.jitter_known = true;
        fields.jitter_x = camera.jitter_x;
        fields.jitter_y = *orientation ? -camera.jitter_y : camera.jitter_y;
        fields.previous_jitter_known = camera.phase_known;
        fields.previous_jitter_x = camera.previous_jitter_x;
        fields.previous_jitter_y = *orientation ? -camera.previous_jitter_y : camera.previous_jitter_y;
        if (fields.depth && !*orientation && camera.unreal) {
          fields.camera_known = true;
          fields.view_to_clip = camera.unreal->projection;
          fields.clip_to_previous = camera.unreal->clip_to_previous;
        }
      }
      if (needs_motion && stream->continuous) {
        stream->motion_pending = candidate.receipt_queued ? internal::MotionRead::COVERAGE : internal::MotionRead::READY;
        fields.motion = std::move(candidate.motion);
        fields.coverage = std::move(candidate.coverage);
        // Keep the conservative mixed label until the pixel counts arrive.
        fields.discovered_motion = !candidate.camera_fill;
#if defined(NR_NEXUS_DEV_CONTROL)
        fields.motion_id = candidate.motion_id;
        fields.rules.object_input = candidate.object_input;
        fields.rules.decode = candidate.decoder;
#endif
      }
    }
    std::unique_lock lock(window.mutex);
    if (window.generation != generation || !window.Current()) return false;
    auto& counts = window.counts;
    ++counts.audited;

    counts.audit_active = true;
    counts.audit_pairs = audit.Pairs();
    counts.audit_skipped = audit.Skipped();
    counts.audit_ratio = audit.BestRatio();
    counts.audit_state = audit.State();
    counts.flip_known = audit.FlipKnown();
    counts.partial_motion = proven && candidate.coverage_insufficient;
    counts.depth_direction_known = reversed.has_value();
    counts.depth_orientation_known = candidate.depth_orientation_known;
    counts.depth_flipped = candidate.depth_flipped;
    counts.watch_windows = audit.WatchWindows();
    counts.motion_losses = audit.Losses();
    counts.camera_frames = camera.history_frames;
    counts.jitter_candidates = camera.jitter.candidates;
    counts.jitter_period = camera.jitter.found ? camera.jitter.period : 0;
    counts.phase_known = camera.phase_known;
    counts.camera_pair = camera.camera_pair;
    counts.convention_known = candidate.convention_known;
    counts.convention_votes = audit.ConventionVotes();
    counts.raw_includes_jitter = candidate.raw_includes_jitter;
    counts.native_pixels = counts.reconstructed_pixels = counts.unknown_pixels = 0;
  }

  const bool translate = dispatch && current_output();
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto decode_start = output_framerate::NowNs();
#endif
  const auto accept_size = [](const ue4::Fields& view) noexcept {
    return AllowsTemporalInput(view.width == view.frame.width && view.height == view.frame.height);
  };
  if (use_audit && translate && fields.frame.sequence) {
    // Some engines only expose a lower render size after a run of
    // successful full-size TAA replacements. Keep the actual dimensions
    // on those frames, including the dispatch and its display receipt.
    const bool full = fields.width == fields.frame.width && fields.height == fields.frame.height;
    fields.color_size_rejected = !(preparing && full) && !accept_size(fields);
    // A TAA shader can read motion and its own history without sampling
    // the scene DSV. The same picker and private plane serve Present later.
    if (!fields.color_size_rejected && fields.motion && !fields.depth) {
      auto& graph = feed::discovery::window;
      std::lock_guard lock(graph.mutex);
      if (graph.tracker && graph.active.load(std::memory_order_relaxed) == context && !graph.tracker->finished) {
        auto& source = graph.tracker->depth_source;
        const auto id = source.AtTemporalPass(context, fields.depth_id);
        if (id && feed::MotionAudit::DecodeDepth(context, source.image, fields.width, fields.height)) {
          fields.depth_id = id;
          fields.depth = source.image.normalized;
        }
      }
    }
    // As in FrameJitterLocked, an unknown raster offset is not a known
    // zero phase. The SDK receives zero for an unreported offset, while
    // the accepted phase-free motion and real depth remain usable.
    if (!fields.color_size_rejected && fields.motion && fields.depth
        && stream->picture.Prepare(context, pass, resources, fields.width, fields.height)) {
      fields.color = stream->picture.input;
    }
  }
  const bool decoded = use_audit || stream->decoder.Decode(context, layout, resources, &fields, translate, translate,
                                                            needs_motion ? &stream->fields : nullptr, accept_size);
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto decode_us = (output_framerate::NowNs() - decode_start) / 1000;
  uint64_t evaluate_us = 0, write_us = 0;
#endif
  if (!decoded) {
    const bool preserve = other_view(stream.get());
    std::unique_lock lock(window.mutex);
#if defined(NR_NEXUS_DEV_CONTROL)
    window.counts.decode_us += decode_us;
#endif
    if (preserve && window.generation == generation && window.Current()) {
      active = stream.release();
      seen = false;
    }
    return false;
  }
  const auto& previous = stream->fields;
  // b0 still establishes the current raster phase, cut flag and history
  // scale when the game uploads b1 through a write-only mapping. A known
  // contradiction invalidates the pair. Missing CPU evidence requires
  // GPU verification before any result can reach the game's history.
  const bool exposure_pair = previous.pre_exposure_known && fields.pre_exposure_known;
  const bool motion_history = use_audit ? stream->continuous : fields.Follows(previous);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (!use_audit && resources.capture_session) {
    feed::internal::CaptureDecoded(context, resources.capture_session, fields,
                                   motion_history ? previous.frame.sequence : 0);
  }
#endif
  // Only a temporal color writer needs to reconcile exposure histories.
  const bool continuous = motion_history && !previous.game_reset && (use_audit || pass.qpc > stream->qpc)
      && (!exposure_pair || std::abs(fields.history_pre_exposure_scale * previous.pre_exposure - fields.pre_exposure)
              <= 1.e-5f * fields.pre_exposure);

  // TAAU reads the active input rectangle. History, the game's dispatch and
  // the private SDK destination all remain at the confirmed output extent.
  const Receipt submission{
      .sequence = pass.frame.sequence, .epoch = pass.frame.epoch,
      .render_width = fields.width, .render_height = fields.height,
      .output_width = pass.frame.width, .output_height = pass.frame.height};
  bool committed = false;
  bool conditional = false;
  bool stale = false;
  // b0/b1 and the conditional GPU writer are specific to the UE path.
  // The audited producer already resolved the raster offset and motion.
  const bool direct = use_audit || (fields.camera_known && fields.previous_jitter_known && exposure_pair);
  const bool reset = stream->reset || reset_picture || (fields.scene_linear != previous.scene_linear)
      || (pass.graph.camera_event && (fields.width != previous.width || fields.height != previous.height));
  ID3D11Buffer* arguments = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto gate_start = output_framerate::NowNs();
#endif
  if (fields.scene_linear) {
    // Seed the first sample even on warmup. The next gate needs the previous
    // actual exposure to verify b0's ratio before trusting its result.
    arguments = stream->gate.Prepare(context, {
        .width = fields.width, .height = fields.height, .reset = reset, .eligible = continuous,
        .last_x = previous.jitter_x, .last_y = previous.jitter_y,
        .cpu_exposure = previous.pre_exposure_known ? previous.pre_exposure : 0.f,
        .output_width = pass.frame.width, .output_height = pass.frame.height, .inferred_layout = fields.layout != 0,
        .packed_globals = fields.packed_globals});
  } else {
    stream->gate.Skip();
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto gate_us = (output_framerate::NowNs() - gate_start) / 1000;
#endif
  std::optional<DispatchResult> result;
  if (translate && continuous && (direct || (arguments && stream->receipts.Prepare(context)))
      && fields.color && fields.motion && fields.depth) {
    if (!stream->scratch) {
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      const D3D11_TEXTURE2D_DESC desc{
          .Width = pass.frame.width, .Height = pass.frame.height, .MipLevels = 1, .ArraySize = 1,
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &stream->scratch))) {
        stream->scratch.Reset();
      }
    }
    LARGE_INTEGER frequency{};
    if (stream->scratch && QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0) {
      stream->retire = retire;
      const FrameDx11 request{
          .source = Source::TEMPORAL, .context = reinterpret_cast<uintptr_t>(stream.get()), .immediate = context,
          .color = {.resource = fields.color.Get()}, .motion = {.resource = fields.motion.Get()},
          .depth = {.resource = fields.depth.Get()}, .output = {.resource = stream->scratch.Get()},
          .render_width = fields.width, .render_height = fields.height,
          .output_width = pass.frame.width, .output_height = pass.frame.height,
          .jitter_x = fields.jitter_known ? fields.jitter_x : 0.f,
          .jitter_y = fields.jitter_known ? fields.jitter_y : 0.f,
          .mv_scale_x = static_cast<float>(fields.width), .mv_scale_y = static_cast<float>(fields.height),
          .pre_exposure = fields.scene_linear ? 1.f : fields.pre_exposure,
          .frame_time_ms = stream->qpc ? static_cast<float>(1000.0 * (pass.qpc - stream->qpc) / frequency.QuadPart) : 0.f,
          .hdr = true, .auto_exposure = true, .depth_inverted = scene_depth::NORMALIZED_INVERTED, .reset = reset,
          .discovered_motion = fields.discovered_motion,
#if defined(NR_NEXUS_DEV_CONTROL)
          .scene_epoch = pass.frame.epoch, .scene_sequence = pass.frame.sequence, .scene_pass = pass.index,
#endif
      };
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto evaluate_start = output_framerate::NowNs();
#endif
      if (!scene_feed::Enabled() || scene_generation != scene_feed::Generation()) return false;
      result = dispatch(request);
#if defined(NR_NEXUS_DEV_CONTROL)
      evaluate_us = (output_framerate::NowNs() - evaluate_start) / 1000;
#endif
      // An unsuccessful Evaluate may already have written its target. The
      // entire request uses private textures, so even a partial write leaves
      // the game's original inputs, UAV and history intact. Only a completed
      // handoff to a single writer can suppress the original API call.
      if (*result == DispatchResult::SUCCESS) {
        {
          std::shared_lock lock(window.mutex);
          stale = window.generation != generation || window.upstream_ns != 0;
        }
        stale = stale || !current_output() || !accept_size(fields);
#if defined(NR_NEXUS_DEV_CONTROL)
        const auto write_start = output_framerate::NowNs();
#endif
        if (!stale && use_audit && !pass.graph.scale_draw && pass.graph.stretch != feed::Stretch::NONE) {
          stream->stretch = submission;
          if (pass.graph.camera_event && resources.camera_result) {
            // Prepare the typed full-resolution camera once. Binding this
            // view alone does not count as delivery to the game's output.
            const auto format = pass.outputs[0].format;
            auto& picture = stream->picture;
            if (picture.Pack(context, stream->scratch.Get(), format, pass.frame.width, pass.frame.height, true)) {
              *resources.camera_result = format == DXGI_FORMAT_R16G16B16A16_FLOAT ? picture.scratch_read : picture.packed_read;
            }
          }
        } else if (!stale && use_audit) {
          committed = stream->picture.Commit(context, pass, resources, stream->scratch.Get());
        } else if (!stale && direct) {
          committed = stream->decoder.Commit(context, pass, resources, stream->scratch.Get());
        } else if (!stale) {
          conditional = stream->decoder.CommitIndirect(context, pass, resources, stream->scratch.Get(), arguments);
          if (conditional) {
            stream->receipts.Submit(context, arguments, submission);
          }
        }
#if defined(NR_NEXUS_DEV_CONTROL)
        write_us = (output_framerate::NowNs() - write_start) / 1000;
#endif
      }
    }
  }
  stream->qpc = pass.qpc;
  if (!use_audit) {
    stream->motion_pending = needs_motion && !fields.game_reset
        && (fields.discovered_motion || (motion_history && !fields.camera_known))
        ? internal::MotionRead::PHASE : internal::MotionRead::NONE;
  }
  if (!needs_motion || (!motion_history && !fields.discovered_motion)) {
    fields.DropMotion();
  }
  // The GPU retained object vectors across a conflicting history. Do not
  // ask a later composer to fill its holes using that same relative camera.
  if (!motion_history && fields.discovered_motion) fields.camera_known = false;
  stream->fields = std::move(fields);
  stream->committed = committed;
  stream->continuous = motion_history;
  stream->reset = !committed && !conditional;
  if (reset && (!stream->reset || stream->stretch)) stream->last_reset = pass.frame.sequence;
  {
    std::unique_lock lock(window.mutex);
    if (use_audit) {
      if (stream->fields.depth) ++window.counts.depth_deliveries;
    } else {
      ++window.counts.decoded;
      if (!known) ++window.counts.engine_decodes;
      window.counts.audit_active = false;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    window.counts.decode_us += decode_us;
    window.counts.gate_us += gate_us;
    window.counts.evaluate_us += evaluate_us;
    window.counts.write_us += write_us;
    if (pass.graph.camera_event) {
      if (stream->fields.motion || stream->fields.depth) ++window.counts.unity_fields;
      if (result) ++window.counts.unity_attempts;
      if (committed) ++window.counts.unity_commits;
    }
#endif
    if (result) {
      ++window.counts.attempts;
      switch (*result) {
        case DispatchResult::BYPASS: ++window.counts.bypassed; break;
        case DispatchResult::FAILED: ++window.counts.failed; break;
        case DispatchResult::SUCCESS:
          if (committed) {
            window.counts.Delivered(submission);
          } else if (conditional) {
            ++window.counts.conditional;
          } else if (!stream->stretch) {
            ++window.counts.undelivered;
            if (stale) {
              ++window.counts.stale_generation;
            } else {
              ++window.counts.write_rejected;
              window.counts.last_write_failure = stream->decoder.LastFailure();
            }
          }
          break;
      }
    }
    if (window.generation == generation && window.Current()) {
      active = stream.release();
    }
  }
  return committed || conditional;
}

}  // namespace renodx::addons::dlss5::sr::scene_dx11
