/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// D3D11 adaptation of MFG Unlocker's live_compose.cpp and compose.hlsl.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#pragma once

#include <d3d11_1.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utility>

#include <embed/scene_audit_decode.h>
#include <embed/scene_audit_luma.h>
#include <embed/scene_audit_motion.h>
#include <embed/scene_depth_ms.h>

#include "../dx11_context_state.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"
#include "scene_camera_dx11.hpp"
#include "scene_depth_dx11.hpp"
#include "scene_inputs_dx11.hpp"
#include "scene_motion_evidence_dx11.hpp"
#include "scene_unity_dx11.hpp"

namespace renodx::addons::dlss5::scene_feed::dx11 {

struct AuditedMotion {
  Frame frame;
  uint32_t width = 0, height = 0;
  // The immediate, unpredicated temporal pass and its input bindings were
  // observed. This is independent of the audit cadence and its verdicts.
  bool sample_observed = false;
  // A proven reading describes only the texels actually written by the game.
  // A missing warning is not evidence of full coverage. The current-frame
  // coverage map is authoritative, independent of camera and jitter evidence.
  bool motion_valid = false, coverage_insufficient = true;
  // Row order is relative to the current temporal input (graph.color),
  // not to a later presentation. If flipped, the output is already corrected.
  bool depth_orientation_known = false, depth_flipped = false;
  bool phase_orientation_known = false, phase_flipped = false;
  bool convention_known = false, raw_includes_jitter = false, receipt_queued = false;
  double no_data_share = 0;  // Audit grid during learning, not this frame's coverage.
  // A known camera can complete the GPU field even before the split
  // between native and reconstructed texels is available for telemetry.
  bool camera_fill = false;
  ComPtr<ID3D11Texture2D> motion;    // RG16F previous UV minus current UV.
  ComPtr<ID3D11Texture2D> coverage;  // R8_UINT, 2 game velocity, 1 camera, 0 unknown.
  ComPtr<ID3D11Texture2D> depth;     // R32F reversed Z. Evidence only until row order is known.
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t motion_id = 0;
  bool object_input = false;
  database::RuleUse decoder;
#endif
};

// One instance per serialized immediate-context stream. Consumers must enqueue
// their reads before the next Observe, and Reset on teardown or route changes.
class MotionAudit {
  using AuditState = ::scene_feed::live_policy::AuditState;
  static constexpr uint32_t HYPOTHESES = ::scene_feed::live_policy::kMaxHypotheses;
  // compose_layout.hlsli has two halves. LumaCS clears both, even when only
  // the primary candidate is measured.
  static constexpr UINT HYPOTHESIS_WORD = 8;
  static constexpr UINT SUM_WORDS = 2 * (HYPOTHESIS_WORD + HYPOTHESES + 4);
  static constexpr UINT MAX_POINTS = 65536;

  struct Constants {
    std::array<UINT, 4> sizes, sources, modes, grid, flips;
    std::array<float, 4> decode;
    float blank[4];
    UINT unused_fill[4];
    float fill_tuning[4];
    UINT unused_flow[4];
    float game_camera[3][4];
    UINT origins[4];
    std::array<UINT, 4> picture_rect;
    std::array<float, 4> picture_scale;
    float jitter_uv[4];  // Aliases the unused lens row, see scene_audit_phase.hlsli.
    UINT unused_turn[4];
    UINT truth[4];
    std::array<float, 4> hypothesis[HYPOTHESES];
    std::array<UINT, 4> flags[HYPOTHESES];
  };
  static_assert(offsetof(Constants, hypothesis) == 304 && sizeof(Constants) == 304 + 32 * HYPOTHESES);

  struct Route {
    uint64_t epoch, layout, shader;
    UINT width, height, output_width, output_height;
    DXGI_FORMAT color_format;
    bool compute;
    MotionFamily family;
    bool valid_motion, turned = false;
    bool operator==(const Route&) const = default;
  };
  struct Target {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11UnorderedAccessView> uav;
    ComPtr<ID3D11ShaderResourceView> srv;
  };
  struct Learning {
    ComPtr<ID3D11ComputeShader> luma, measure;
    ComPtr<ID3D11SamplerState> linear_clamp;
    Target current, previous;
    ComPtr<ID3D11Buffer> sums;
    ComPtr<ID3D11UnorderedAccessView> uav, other;
    uint64_t history = 0;
  };
  // The GPU writes one adjacent picture stream. Each rotating attachment
  // owns its outstanding query and convention, even before it is proven.
  struct Pending {
    ComPtr<ID3D11Buffer> staging;
    ComPtr<ID3D11Query> ready;
    bool pending = false, compared = false, oriented = false;
    ComparedFields fields;
    uint32_t phase_signs = 0, quiet_pairs = 0, pause = 0;
    uint32_t mover_reading = UINT32_MAX;
    uint32_t mirror[::scene_feed::live_policy::kMaxHypotheses]{};
    bool mirror_ready = false;
    internal::MotionConvention convention;
  };

  Route route_{};
  uint64_t sequence_ = 0;
  MotionAudits<Pending> candidates_;
  ::scene_feed::live_policy::Orientation orientation_;
  uint64_t depth_id_ = 0;
  DXGI_FORMAT depth_format_ = DXGI_FORMAT_UNKNOWN;
  std::optional<bool> reversed_;
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3DDeviceContextState> private_state_;
  ComPtr<ID3D11Buffer> constants_;
  Learning learning_;
  ComPtr<ID3D11ComputeShader> decode_;
  Target motion_, coverage_, depth_;
  internal::MotionCoverage receipts_;
  bool want_motion_ = true, previous_phase_ = false, previous_flip_ = false;
  float previous_x_ = 0, previous_y_ = 0;

  static bool PrepareContext(const ComPtr<ID3D11Device>& device, ComPtr<ID3DDeviceContextState>& state,
                             ComPtr<ID3D11Buffer>& constants) noexcept {
    if (!state || !constants) {
      ComPtr<ID3D11Device1> native;
      const auto level = device->GetFeatureLevel();
      D3D_FEATURE_LEVEL selected{};
      D3D11_BUFFER_DESC desc{.ByteWidth = sizeof(Constants), .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      if (level < D3D_FEATURE_LEVEL_11_0 || FAILED(device.As(&native))
          || FAILED(native->CreateDeviceContextState(dx11_context_state::Flags(device.Get()), &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device),
                                                     &selected, state.ReleaseAndGetAddressOf()))
          || FAILED(device->CreateBuffer(&desc, nullptr, constants.ReleaseAndGetAddressOf()))) return false;
    }
    return true;
  }

  using Trial = MotionAudits<Pending>::Entry;
  bool Collect(ID3D11DeviceContext* context, Trial& trial, internal::PhaseCosts& phase_costs,
               uint32_t& observed_signs, bool& check_motion) noexcept {
    namespace policy = ::scene_feed::live_policy;
    if (trial.pending) {
      D3D11_MAPPED_SUBRESOURCE mapped{};
      HRESULT read = context->GetData(trial.ready.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (read == S_OK) {
        read = context->Map(trial.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
      }
      if (read == S_FALSE || read == DXGI_ERROR_WAS_STILL_DRAWING) {
        check_motion = false;
      } else {
        if (FAILED(read)) return false;
        const auto* words = static_cast<const UINT*>(mapped.pData);
        policy::AuditPair pair{};
        pair.compared = trial.compared;
        pair.samples = words[0];
        pair.noData = words[1];
        pair.still = words[2];
        ComparedFields::Edges(pair, words);
        for (UINT i = 0; i < trial.count; ++i) {
          pair.warped[i] = words[HYPOTHESIS_WORD + i];
        }
        ReadMoverCosts(pair, trial.mover_reading, words);
        const auto camera_pixels = CameraMotionPixels(trial.mover_reading, words);
        if (trial.phase_signs) {
          const UINT OFFSET = trial.fields.Alternative() ? SUM_WORDS : SUM_WORDS / 2;
          phase_costs = {words[OFFSET], words[OFFSET + 1], words[OFFSET + 2], words[OFFSET + 3], words[OFFSET + 4]};
          observed_signs = trial.phase_signs;
          trial.phase_signs = 0;
        }
        std::array<UINT, SUM_WORDS / 2> alternative{};
        if (trial.fields.Alternative()) std::memcpy(alternative.data(), words + SUM_WORDS / 2, sizeof(alternative));
        context->Unmap(trial.staging.Get(), 0);
        trial.pending = false;
        if (phase_costs.samples > MAX_POINTS || pair.samples > MAX_POINTS || pair.noData > MAX_POINTS - pair.samples
            || pair.orient.edges[0] > MAX_POINTS || pair.orient.edges[1] > MAX_POINTS) return false;
        if (trial.oriented) {
          orientation_.Add(pair.orient);
        }
        if (pair.compared) {
          const auto skipped = trial.audit.Skipped();
          candidates_.Add(trial, pair, trial.fields.frame, camera_pixels);
          // A still scene may never supply a qualifying pair. Once a full
          // window tells us nothing, check a fresh adjacent pair intermittently.
          trial.quiet_pairs = (trial.audit.Skipped() > skipped ? trial.quiet_pairs + 1 : 0);
          if (!trial.audit.FlipKnown() && trial.quiet_pairs >= policy::kRejectAuditPairs) {
            // One adjacent pair per watch period, at offsets 0, 16, 1, 17, ...
            // A fixed offset can miss every pulse of periodic motion.
            constexpr auto period = policy::kWatchEveryFrames;
            const auto offset = [](uint32_t i) { return (i / 2 + (i % 2) * (period / 2)) % period; };
            const auto probe = trial.quiet_pairs - policy::kRejectAuditPairs;
            // The seed, comparison and readback already take three frames.
            trial.pause = period + offset(probe) - (probe ? offset(probe - 1) : 0) - 3;
            check_motion = false;
          }
          if (trial.audit.State() == AuditState::eRejected) {
            check_motion = false;
          }
        }
        if (trial.fields.Alternative()) candidates_.Compare(&trial, pair, trial.fields, alternative.data());
      }
    }
    return true;
  }

 public:
  // The game viewport can occupy part of a pooled allocation. Use its
  // own dimensions independently of the resolution of the motion field.
  static bool DecodeDepth(ID3D11DeviceContext* context, discovery::DepthImage& image,
                          uint32_t width = 0, uint32_t height = 0,
                          discovery::DepthSource::VertexCamera* vertex = nullptr, uint64_t sequence = 0) noexcept {
    if (!width) width = image.active.width;
    if (!height) height = image.active.height;
    if (!image.plane || !width || !height) return false;
    const bool resized = width != image.output_width || height != image.output_height;
    // A prior reader can resolve MSAA depth without needing motion.
    // Keep that resolve, but allow the owner to project its VS camera.
    const bool resolved = image.decoded && !resized;
    if (resolved && (!vertex || !sequence || vertex->history.sequence == sequence)) return true;
    if (resized) image.decoded = false;
    ComPtr<ID3D11DeviceContext1> immediate;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&immediate)))
        || !PrepareContext(device, image.state, image.constants)) return false;
    const bool multisampled = image.samples.Count > 1;
    if (!image.decode) {
      const auto create = [&](const auto& bytes) {
        return device->CreateComputeShader(bytes.data(), bytes.size(), nullptr, &image.decode);
      };
      if (FAILED(multisampled ? create(__scene_depth_ms) : create(__scene_audit_decode))) return false;
    }
    if (!image.output || resized) {
      D3D11_TEXTURE2D_DESC desc{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
                                .Format = DXGI_FORMAT_R32_FLOAT, .SampleDesc = {1, 0},
                                .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
      if (FAILED(device->CreateTexture2D(&desc, nullptr, image.normalized.ReleaseAndGetAddressOf()))
          || FAILED(device->CreateUnorderedAccessView(image.normalized.Get(), nullptr,
                                                       image.output.ReleaseAndGetAddressOf()))) return false;
      image.output_width = width;
      image.output_height = height;
    }
    Constants cb{};
    cb.sizes = {width, height, image.active.width, image.active.height};
    cb.origins[0] = image.active.x;
    cb.origins[1] = image.active.y;
    cb.modes[0] = 1;
    cb.flips[3] = scene_depth::RawInverted(image.reversed);
    if (image.encoding != DepthEncoding::DEVICE) {
      // The depth-only dispatch has no velocity input. Use its float4
      // SRV for the packed scene and its decode row for the projection.
      if (multisampled || !image.depth_from_w[1]) return false;
      cb.truth[0] = static_cast<UINT>(image.encoding);
      cb.decode[0] = image.depth_from_w[0];
      cb.decode[1] = image.depth_from_w[1];
    }
    ID3D11UnorderedAccessView* writes[]{image.output.Get(), nullptr, nullptr};
    UINT outputs = 1;
    if (vertex && sequence) {
      // Use only this segment's matched constants or completed VS sample.
      // Never wait for Map or borrow another frame's pose.
      auto camera = image.camera;
      if (!camera && image.sample.values && image.sample.Read(context, camera) == S_FALSE) vertex->looks.Relearn();
      float transform[11];
      if (image.AdvanceCamera(vertex->history, camera, cb.flips[3] != 0, sequence, transform)
          && vertex->Prepare(device.Get(), width, height)) {
        std::memcpy(cb.game_camera, transform, sizeof(transform));
        cb.modes[0] = 2;
        writes[1] = vertex->vectors.Get();
        writes[2] = vertex->mask.Get();
        outputs = 3;
      } else if (resolved) {
        return true;
      }
    }
    ComPtr<ID3DDeviceContextState> saved;
    immediate->SwapDeviceContextState(image.state.Get(), &saved);
    context->UpdateSubresource(image.constants.Get(), 0, nullptr, &cb, 0, 0);
    context->CSSetConstantBuffers(0, 1, image.constants.GetAddressOf());
    const UINT plane_slot = (multisampled ? 9u : cb.truth[0] ? 1u : 0u);
    context->CSSetShaderResources(plane_slot, 1, image.plane.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, outputs, writes, nullptr);
    context->CSSetShader(image.decode.Get(), nullptr, 0);
    context->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    ID3D11ShaderResourceView* empty = nullptr;
    ID3D11UnorderedAccessView* unused[3]{};
    context->CSSetShaderResources(plane_slot, 1, &empty);
    context->CSSetUnorderedAccessViews(0, outputs, unused, nullptr);
    immediate->SwapDeviceContextState(saved.Get(), nullptr);
    if (vertex) vertex->published = outputs == 3 ? sequence : 0;
    image.decoded = true;
    return true;
  }

  void Reset() noexcept { *this = {}; }
  AuditState State() const noexcept { return candidates_.Current().audit.State(); }
  uint32_t Pairs() const noexcept { return candidates_.Current().audit.Pairs(); }
  uint32_t Skipped() const noexcept { return candidates_.Current().audit.Skipped(); }
  double BestRatio() const noexcept { return candidates_.Current().audit.BestRatio(); }
  bool FlipKnown() const noexcept { return candidates_.Current().audit.FlipKnown(); }
  uint32_t DepthVotes(bool flipped) const noexcept { return orientation_.Votes(flipped); }
  bool ByMovers() const noexcept { return candidates_.Current().audit.ByMovers(); }
  bool Measured(uint64_t key) const noexcept {
    return key && candidates_.Current().image.key == key && Pairs() && FlipKnown() && !ByMovers();
  }
  uint32_t WatchWindows() const noexcept { return candidates_.Current().audit.Windows(); }
  uint32_t Losses() const noexcept { return candidates_.Current().audit.Losses(); }
  // Finish the last comparison after the source stops supplying a second
  // field. This does not advance frame identity or create another query.
  bool CollectPending(ID3D11DeviceContext* context) noexcept {
    if (!context || !device_) return false;
    bool received = false;
    for (;;) {
      Trial* first = nullptr;
      for (auto& item : candidates_.Entries()) {
        if (item.pending && (!first || item.fields.frame < first->fields.frame)) first = &item;
      }
      if (!first) return received;
      internal::PhaseCosts costs{};
      uint32_t signs = 0;
      bool check = false;
      if (!Collect(context, *first, costs, signs, check)) {
        first->pending = false;
        continue;
      }
      if (first->pending) return received;
      if (signs) first->convention.Add(costs, signs);
      received = true;
    }
  }

  bool TakeFeedback(bridge::MotionFeedback& result) noexcept { return candidates_.TakeFeedback(result); }
  bool TakeRejection(uint64_t& key, uint64_t& sequence) noexcept { return candidates_.TakeRejection(key, sequence); }
  bool TakeSelection(uint64_t& motion, uint64_t& depth) noexcept { return candidates_.TakeSelection(motion, depth); }
  bool NeedsAlternate(uint64_t sequence) const noexcept { return candidates_.NeedsAlternate(sequence); }
  bool NeedsDepthAlternate(uint64_t sequence) const noexcept { return candidates_.NeedsDepthAlternate(sequence); }

  uint32_t ConventionVotes() const noexcept { return candidates_.Current().convention.Votes(); }

  std::optional<MotionReceipt> Poll(ID3D11DeviceContext* context, uint64_t sequence, uint64_t epoch,
                                    bool* pending = nullptr) noexcept {
    return receipts_.Poll(context, sequence, epoch, motion_.texture.Get(), coverage_.texture.Get(),
                          route_.width, route_.height, pending);
  }

  // Same AuditCS and adjacent image test as the temporal path. The two
  // inputs here are private copies from a single Unity camera marker.
  bool ObserveScene(ID3D11DeviceContext* context, Frame frame, const discovery::UnitySceneSource& source,
                    AuditedMotion* output) noexcept {
    if ((!source.visible && !source.scale_pass && !source.camera_event) || !source.paired || !source.color.view || !source.velocity.view) return false;
    // The upstream Unity reading is for Built-in only. Scriptable
    // pipelines use the full image comparison without an engine hint.
    frame.family = source.request.urp ? MotionFamily::eNone : MotionFamily::eUnityBuiltIn;
    Pass images{.frame = frame, .input_count = 2};
    images.inputs[0] = source.color.source;
    images.inputs[1] = source.velocity.source;
    images.graph = {.color = 0, .motion = 1, .width = images.inputs[0].width, .height = images.inputs[0].height};
    Resources textures;
    textures.inputs[0] = source.color.image;
    textures.inputs[1] = source.velocity.image;
    const bool proven = Observe(context, images, textures, output, std::nullopt, false, nullptr, true, &source);
    if (proven && output->motion && Measured(source.velocity.source.id)) {
      source.ProveMotion();
    }
    return proven;
  }

  // Live fields are source snapshots, not bindings of a TAA shader. A
  // depth-only observation also uses the shared color edge comparison.
  bool ObserveLive(ID3D11DeviceContext* context, const Frame& frame, const discovery::LiveField& color,
                   const discovery::LivePairs& live, AuditedMotion* output, const SceneCameraEvidence* camera = nullptr,
                   uint32_t width = 0, uint32_t height = 0) noexcept {
    Pass images{.frame = frame, .input_count = 3};
    images.inputs[0] = color.surface;
    images.inputs[1] = live.motion.surface;
    images.inputs[2] = live.depth.surface;
    images.graph = {.color = 0, .depth = live.depth ? 2u : UINT32_MAX, .motion = 1,
                    .width = width ? width : color.active.width, .height = height ? height : color.active.height};
    const auto sample = [camera](bool, bool) { return camera ? *camera : SceneCameraEvidence{}; };
    return Observe(context, images, {}, output, live.depth.reversed, true, sample, bool(live.motion),
                   nullptr, nullptr, &live, &color);
  }

  // The reading, per-pixel coverage and raster convention are separate.
  // The GPU mask accompanies the field. Poll only reports its pixel counts.
  // The callback returns raw depth-space raster phases, before any Y flip.
  template <class Camera = std::nullptr_t>
  bool Observe(ID3D11DeviceContext* context, const Pass& pass, const Resources& resources,
               AuditedMotion* output, std::optional<bool> reversed = std::nullopt,
               bool independent_depth = false, Camera&& resolve_camera = nullptr, bool want_motion = true,
               const discovery::UnitySceneSource* unity = nullptr,
               const discovery::DepthImage* attachment = nullptr, const discovery::LivePairs* live = nullptr,
               const discovery::LiveField* displayed = nullptr) noexcept {
    namespace policy = ::scene_feed::live_policy;
    if (output) {
      *output = {};
    }
    const auto invalidate = [&]() {
      Reset();
      if (output) {
        *output = {};
      }
      return false;
    };
    auto graph = pass.graph;
    if ((!want_motion && !independent_depth)
        || !context || !output || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
        || !pass.frame.sequence || !pass.frame.epoch || !pass.frame.width || !pass.frame.height
        || (!displayed && !unity && (!graph.accepted || !graph.temporal || !graph.layout || !pass.shader.generation))
        || pass.input_count > pass.inputs.size() || graph.color >= pass.input_count || graph.motion >= pass.input_count
        || graph.motion == graph.color) return invalidate();
    const auto& color = pass.inputs[graph.color];
    const auto& motion = pass.inputs[graph.motion];
    if (!graph.width || !graph.height || !color.width || !color.height
        || (!displayed && (!color.id || !motion.id || color.id == motion.id
            || (!graph.part && (color.width != graph.width || color.height != graph.height))))) return invalidate();

    internal::phase_policy::Pass offset;
    auto profile = (displayed ? MotionProfile{pass.frame.family, want_motion}
                    : unity ? MotionProfile{pass.frame.family, true}
                            : internal::ReadMotionProfile(pass, resources, &offset));
    if (!unity) {
      profile.encoding = motion.motion_encoding;
    }
    if (offset.found) {
      graph.width = offset.partWidth;
      graph.height = offset.partHeight;
    }
    // Compose's Matching maps the output to each source, and Drawn clamps
    // the two cut edges in Creation. Luma UVs always use the allocation size.
    const bool shared_size = motion.width == color.width && motion.height == color.height;
    const UINT motion_width = displayed ? live->motion.active.width : shared_size ? graph.width : motion.width;
    const UINT motion_height = displayed ? live->motion.active.height : shared_size ? graph.height : motion.height;
    // A packed-alpha reader owns its projection. Only resolved device
    // depth can enter the ordinary motion and edge comparison here.
    const auto* z = (graph.depth < pass.input_count && pass.inputs[graph.depth].depth_encoding == DepthEncoding::DEVICE
                         ? &pass.inputs[graph.depth] : nullptr);
    const bool use_attachment = !z && attachment && attachment->plane && attachment->encoding == DepthEncoding::DEVICE;
    policy::SceneRegion z_region;
    DXGI_FORMAT z_format = DXGI_FORMAT_UNKNOWN;
    if (use_attachment) {
      z_region = attachment->active;
      z_format = discovery::DepthPlaneFormat(attachment->format);
    } else if (z) {
      z_region = displayed ? live->depth.active : policy::SceneRegion{graph.width, graph.height};
      z_format = z->format;
    }
    const ReadingLayout layout{.route = ReadingLayout::Route::DX11, .pass = graph.layout,
        .depth = z_format, .same_grid = z_region.width && z_region.width == motion_width && z_region.height == motion_height,
        .offset = z_region.x || z_region.y || (displayed && (live->motion.active.x || live->motion.active.y)),
        .upside_down = unity && unity->turned,
        .source_layout = (unity ? unity->motion_layout : 0)};
    want_motion = want_motion && profile.valid;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const Route route{.epoch = pass.frame.epoch, .layout = graph.layout, .shader = pass.shader.generation,
                      .width = graph.width, .height = graph.height,
                      .output_width = pass.frame.width, .output_height = pass.frame.height,
                      .color_format = color.format, .compute = pass.compute,
                      .family = pass.frame.family, .valid_motion = profile.valid, .turned = layout.upside_down};
    if (device == device_ && route == route_ && pass.frame.sequence <= sequence_) return invalidate();
    if (device != device_ || route != route_ || pass.frame.sequence != sequence_ + 1) {
      const auto prior = candidates_.suggestion;
      const bool same_device = device == device_;
      Reset();
      if (same_device) candidates_.suggestion = prior;
      device_ = device;
      route_ = route;
    }
    sequence_ = pass.frame.sequence;
    receipts_.Expire();
    auto& work = learning_;
    if (want_motion != want_motion_) {
      want_motion_ = want_motion;
      for (auto& item : candidates_.Entries()) {
        if (item.audit.State() != AuditState::eProven) item = {};
        item.phase_signs = item.quiet_pairs = item.pause = 0;
        item.compared = item.paused = false;
      }
      work.history = 0;
      previous_phase_ = false;
      motion_ = {};
      coverage_ = {};
      receipts_ = {};
    }
    auto identity = internal::MotionIdentity(pass);
    if (displayed && live->motion.key) identity = {live->motion.key, 0};
    const auto reading_format = MotionReadingFormat(motion.format);
    auto& trial = candidates_.Select(sequence_, identity[0], identity[1], motion_width, motion_height,
                                     motion.format, reading_format, layout, profile);
    if (route.turned && !trial.mirror_ready) {
      if (!policy::MirrorMap(trial.readings, trial.count, trial.mirror)) return invalidate();
      trial.mirror_ready = true;
    }
    bool check_motion = !trial.learned.Direct() && (want_motion || trial.audit.FlipKnown()) && trial.count
                        && (trial.audit.State() != AuditState::eRejected || trial.audit.Rest());
    if (trial.pause) {
      --trial.pause;
      check_motion = false;
    }

    internal::PhaseCosts phase_costs{};
    uint32_t observed_signs = 0;
    const bool same_depth = z ? depth_id_ == z->id && depth_format_ == z->format && reversed == reversed_
                              : depth_id_ == 0;
    if (!same_depth) {
      // Only the depth-edge votes depend on this SRV. Phase compares
      // adjacent images, raster offsets and the motion field.
      orientation_.Reset();
      for (auto& item : candidates_.Entries()) item.oriented = false;
      depth_id_ = (z ? z->id : 0);
      depth_format_ = (z ? z->format : DXGI_FORMAT_UNKNOWN);
      reversed_ = reversed;
    }
    if (!Collect(context, trial, phase_costs, observed_signs, check_motion)) return invalidate();

    // A temporal pass still needs the game's currently bound views.
    // The event route reads only this frame's private, typed snapshots.
    const auto binding = [&](UINT index, ID3D11ShaderResourceView** view) {
      if (displayed) {
        const auto& field = index == graph.color ? *displayed : index == graph.depth ? live->depth : live->motion;
        return field && SUCCEEDED(field.view.CopyTo(view));
      }
      const auto& input = pass.inputs[index];
      if (input.slot >= D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT || input.mip != 0 || !input.id
          || !input.width || !input.height || !resources.inputs[index]) return false;
      if (unity) {
        if (FAILED((index == graph.color ? unity->color.view : unity->velocity.view).CopyTo(view))) return false;
      } else if (pass.compute) {
        context->CSGetShaderResources(input.slot, 1, view);
      } else {
        context->PSGetShaderResources(input.slot, 1, view);
      }
      if (!*view) return false;
      D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
      (*view)->GetDesc(&desc);
      ComPtr<ID3D11Resource> resource;
      (*view)->GetResource(&resource);
      return desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D && desc.Texture2D.MostDetailedMip == 0
             && desc.Format == input.format && resource.Get() == resources.inputs[index].Get()
             && (unity || internal::SurfaceId(resource.Get()) == input.id);
    };
    ComPtr<ID3D11ShaderResourceView> scene, velocity, depth, partner;
    if (((!displayed || want_motion) && !binding(graph.motion, &velocity)) || !binding(graph.color, &scene)
        || (graph.motion_previous != UINT32_MAX && (graph.motion_previous >= pass.input_count
            || !binding(graph.motion_previous, &partner)))) return invalidate();
    const bool depth_bound = z && (displayed || (z->kind == Kind::DEPTH && z->id != motion.id && z->id != color.id
                             && z->width == color.width && z->height == color.height)) && binding(graph.depth, &depth);
    if (!want_motion && !depth_bound) return invalidate();
    // A depth-only consumer may still depend on the proven row order.
    // Keep only the periodic watch until independent edges settle. A
    // disagreement requires fresh evidence, not a switch to the other vote.
    if (!want_motion && trial.audit.FlipKnown() && !trial.learned.Direct()) {
      const auto edges = orientation_.Verdict();
      if (!same_depth || edges != policy::Orient::eUnknown) {
        if (edges != policy::Orient::eUnknown
            && (edges == policy::Orient::eFlipped) != trial.readings[trial.audit.Best()].flipped) {
          orientation_.Reset();
          candidates_.suggestion = trial.learned = {};
          trial.oriented = false;
        }
        trial.learned.Start(profile, trial.audit, reading_format, trial.count, trial.readings, layout, motion.format);
        trial.compared = false;
        work.history = 0;
      }
    }
    // live.cpp PrepareLocked: the selected velocity reading can stand
    // while the image test still resolves the row order of other planes.
    const bool proven = trial.audit.State() == AuditState::eProven;
    const bool flip_known = trial.audit.FlipKnown();
    trial.paused = trial.pause != 0;
    const auto probe = candidates_.Probe(sequence_);
    const auto points = (graph.width / 2 / policy::kAuditStride) * (graph.height / 2 / policy::kAuditStride);
    // live.cpp's watch compares adjacent frames, never two isolated probes.
    check_motion = check_motion && (want_motion || proven) && points >= policy::kMinAuditSamples
                   && (!flip_known || probe.seed || probe.watch);
    const bool compare = check_motion && work.history && work.history + 1 == sequence_ && (!flip_known || probe.watch);
    bool use_depth = depth_bound && (proven || independent_depth);
    if (!use_depth) {
      orientation_.Reset();
      trial.oriented = false;
    }
    ComPtr<ID3D11Predicate> predicate;
    BOOL expected = FALSE;
    context->GetPredication(&predicate, &expected);
    if (predicate && !displayed) return invalidate();  // Only a pending game draw can still be suppressed.
    ComPtr<ID3D11DeviceContext1> immediate;
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&immediate)))) return invalidate();
    // A missing or rebound depth view cannot invalidate the velocity SRV.
    output->sample_observed = depth_bound || (want_motion && (proven || graph.depth == UINT32_MAX));
    if (output->sample_observed || proven) {
      output->frame = pass.frame;
      output->width = graph.width;
      output->height = graph.height;
    }
    // MFG Unlocker TurnedReading: a Unity camera texture is upside
    // down relative to the presented screen. The stored vectors stay put.
    const auto best = proven && route.turned ? trial.mirror[trial.audit.Best()] : trial.audit.Best();
    const auto reading = proven ? profile.Decode(trial.readings[best], motion_width, motion_height) : policy::Decode{};
    const auto edges = orientation_.Verdict();
    const auto flip = policy::DecideFlip(policy::Flip::eAuto, flip_known, reading.flipped != 0, edges);
    const bool disagreement = flip_known && edges != policy::Orient::eUnknown
                              && (edges == policy::Orient::eFlipped) != flip.flipped;
    const bool oriented = !disagreement && (flip.source == policy::FlipSource::eEdges
                                             || flip.source == policy::FlipSource::eVelocity);
    output->phase_orientation_known = output->sample_observed && oriented;
    output->phase_flipped = output->phase_orientation_known && flip.flipped;
    output->motion_valid = proven;
    output->no_data_share = trial.audit.NoDataShare();
    output->coverage_insufficient = !proven || reading.marker || trial.audit.ByMovers() || output->no_data_share > 0;

    SceneCameraEvidence camera;
    if constexpr (!std::is_same_v<std::remove_cvref_t<Camera>, std::nullptr_t>) {
      if (output->sample_observed) {
        camera = resolve_camera(output->phase_orientation_known, output->phase_flipped);
      }
    }
    const bool have_phase = want_motion && proven && output->phase_orientation_known
                            && camera.phase_known
                            && std::abs(camera.jitter_x) <= 1.f && std::abs(camera.jitter_y) <= 1.f
                            && std::abs(camera.previous_jitter_x) <= 1.f && std::abs(camera.previous_jitter_y) <= 1.f;
    const bool phase_pair = have_phase && previous_phase_ && previous_flip_ == flip.flipped
                            && std::abs(previous_x_ - camera.previous_jitter_x) < 1.e-5f
                            && std::abs(previous_y_ - camera.previous_jitter_y) < 1.e-5f;
    // A completed comparison describes the reading it was submitted for.
    // Losing a CB mirror does not change that encoding. Keep a measured
    // jittered reading jittered until the audit actually changes.
    if (!proven) trial.convention.Reset();
    else if (observed_signs) trial.convention.Add(phase_costs, observed_signs);
    const bool current_only = profile.encoding.CurrentJitter();
    const bool phase_available = (current_only ? camera.current_phase_known || camera.phase_known
                                               : have_phase && (!previous_phase_ || phase_pair));
    previous_phase_ = have_phase;
    previous_flip_ = flip.flipped;
    previous_x_ = camera.jitter_x;
    previous_y_ = camera.jitter_y;
    const float dx = camera.previous_jitter_x - camera.jitter_x;
    const float dy = (camera.previous_jitter_y - camera.jitter_y) * (flip.flipped ? -1.f : 1.f);
    const bool known_phase = current_only || profile.encoding.ObjectVelocity();
    const bool phase_probe = !known_phase && have_phase && !trial.pending
                             && (trial.convention.Learning() || (!trial.learned.Direct() && (probe.seed || probe.watch)))
                             && std::abs(dx) > 1.e-5f && std::abs(dy) > 1.e-5f;
    const bool compare_phase = phase_probe && phase_pair && work.history + 1 == sequence_;
    // Unity Built-in writes camera and object motion without raster
    // jitter. Still require the image audit to establish encoding and axis.
    output->convention_known = ((unity || known_phase) && proven) || trial.convention.IncludesJitter().has_value();
    output->raw_includes_jitter = current_only || trial.convention.IncludesJitter().value_or(false);
    // live_compose.cpp converts the game's camera from the stored
    // rows and Z to the display orientation and near-one convention.
    // Predict from the same coefficients in the existing decode dispatch.
    // A saved DSV has its own viewport. Use it in this decode when
    // the shader only reads motion. Independent D still has its normal
    // Present reader, including the MSAA decoder and VS camera history.
    auto& camera_rows = camera.clip_to_previous;
    // Compare game motion against the same camera used to fill holes.
    // A game can write just moving objects. The sparse proof precedes
    // publication, so a decoded plane or phase receipt is not needed here.
    const auto measured = trial.audit.Measured();
    const bool camera_ready = (depth_bound || use_attachment) && camera.camera_pair
        && (scene_depth::RawInverted(reversed)
            || policy::MirrorCameraDepth(camera_rows.data(), camera_rows.data(), true));
    if (camera_ready && flip.flipped) policy::TurnCameraRows(camera_rows.data());
    const bool movers = compare && camera_ready && measured < trial.count;
    // The stored reading establishes no density. Let the decoder fill
    // actual empty texels without reporting an unmeasured sparse grid.
    const bool fill = camera_ready && (output->coverage_insufficient || trial.learned.Direct())
                      && (use_depth || use_attachment) && oriented;
    // As for a displayed image, publish the audited velocity with its
    // mask while phase measurements are still learning. Only a reading
    // known to contain jitter needs the current raster difference.
    bool publish = want_motion && proven && (!output->raw_includes_jitter || phase_available);
    // Do not start an edge-only readback while seeding a motion pair.
    const bool paired_depth = live && live->depth.key && live->other_depth && live->other_depth.key
                              && live->depth.key != live->other_depth.key;
    const bool orient = !trial.pending && use_depth && points >= policy::kMinOrientEdges
                        && (paired_depth || ((!check_motion || compare)
                            && ((!flip_known && edges == policy::Orient::eUnknown)
                                || (!trial.learned.Direct() && sequence_ % policy::kWatchEveryFrames == 1))));
    const bool seed = probe.rotating && probe.seed && want_motion && points >= policy::kMinAuditSamples;
    const bool measure = check_motion || phase_probe || seed || orient;
    if (!measure && !publish && !use_depth) return proven;
    if (!PrepareContext(device, private_state_, constants_)) return invalidate();

    const auto target = [&](UINT width, UINT height, DXGI_FORMAT format, bool sampled, Target* result) {
      if (result->uav) return true;
      D3D11_TEXTURE2D_DESC desc{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
                                .Format = format, .SampleDesc = {1, 0},
                                .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
      return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &result->texture))
             && SUCCEEDED(device->CreateUnorderedAccessView(result->texture.Get(), nullptr, &result->uav))
             && (!sampled || SUCCEEDED(device->CreateShaderResourceView(result->texture.Get(), nullptr, &result->srv)));
    };
    Constants cb{}, other{};
    ComparedFields fields{.frame = sequence_};
    cb.truth[2] = profile.encoding.ShaderFlags();
    cb.sizes = {graph.width, graph.height};
    if (displayed) {
      cb.origins[2] = live->motion.active.x;
      cb.origins[3] = live->motion.active.y;
    }
    cb.picture_scale = {1.f / color.width, 1.f / color.height, 0.f, graph.cut ? 1.f : 0.f};
    cb.sources = {motion_width, motion_height};
    if ((publish || use_depth) && !decode_
        && FAILED(device->CreateComputeShader(__scene_audit_decode.data(), __scene_audit_decode.size(),
                                              nullptr, &decode_))) return invalidate();
    if (publish && (!target(graph.width, graph.height, DXGI_FORMAT_R16G16_FLOAT, false, &motion_)
                    || !target(graph.width, graph.height, DXGI_FORMAT_R8_UINT, false, &coverage_))) {
      motion_ = {};
      coverage_ = {};
      publish = false;
      if (!measure && !use_depth) return proven;
    }
    if ((publish || movers) && use_attachment) {
      depth = attachment->plane;
      if (publish) use_depth = true;
    }
    // Only the temporal observer polls learning receipts. Direct readers
    // and live snapshots use the GPU mask, including camera-filled holes.
    const bool count_pixels = publish && !trial.learned.Direct() && !unity && !displayed
                              && receipts_.Prepare(device.Get(), context, pass.frame);
    if (publish) cb.modes[1] = 1;
    if (count_pixels) cb.truth[3] = receipts_.Ticket();
    if (publish || compare_phase) {
      cb.decode = {reading.biasX, reading.biasY, reading.scaleX / motion_width, reading.scaleY / motion_height};
      cb.modes[2] = reading.marker | (reading.curve << 1u);
      cb.flips[1] = reading.flipped;
      if (current_only) {
        const auto correction = profile.encoding.Cancellation(camera.jitter_x, camera.jitter_y, graph.width, graph.height);
        cb.jitter_uv[0] = correction[0];
        cb.jitter_uv[1] = correction[1];
      } else {
        cb.jitter_uv[0] = dx / graph.width;
        cb.jitter_uv[1] = dy / graph.height;
      }
      cb.truth[2] |= (compare_phase ? 1u : 0u) | (output->raw_includes_jitter ? 2u : 0u);
    }
    if (use_depth && !target(graph.width, graph.height, DXGI_FORMAT_R32_FLOAT, false, &depth_)) {
      if (!publish) return invalidate();
      use_depth = false;
    }
    if (use_depth) cb.modes[0] = fill && publish ? 3u : 1u;
    if (movers) {
      cb.truth[1] = measured + 1;
      cb.blank[3] = 1.f;  // Column uses near-one depth, as does the camera fill.
    }
    if (use_depth || movers) {
      if (movers || (fill && publish)) std::memcpy(cb.game_camera, camera_rows.data(), sizeof(camera_rows));
      cb.sizes[2] = z_region.width;
      cb.sizes[3] = z_region.height;
      cb.origins[0] = z_region.x;
      cb.origins[1] = z_region.y;
      cb.flips[0] = flip.flipped;
      cb.flips[2] = orient;
      cb.flips[3] = scene_depth::RawInverted(reversed);
    }
    if (measure) {
      const UINT width = graph.width / 2, height = graph.height / 2;
      UINT spacing = policy::kAuditStride;
      while (uint64_t(width / spacing) * (height / spacing) > MAX_POINTS) {
        ++spacing;
      }
      if (!work.luma) {
        D3D11_SAMPLER_DESC sampler{.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                                    .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                                    .MaxAnisotropy = 1, .ComparisonFunc = D3D11_COMPARISON_NEVER};
        D3D11_BUFFER_DESC sums{.ByteWidth = SUM_WORDS * sizeof(UINT), .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
                               .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS};
        D3D11_UNORDERED_ACCESS_VIEW_DESC uav{.Format = DXGI_FORMAT_R32_TYPELESS,
                                            .ViewDimension = D3D11_UAV_DIMENSION_BUFFER};
        uav.Buffer = {0, SUM_WORDS, D3D11_BUFFER_UAV_FLAG_RAW};
        if (FAILED(device->CreateComputeShader(__scene_audit_luma.data(), __scene_audit_luma.size(), nullptr, &work.luma))
            || FAILED(device->CreateComputeShader(__scene_audit_motion.data(), __scene_audit_motion.size(), nullptr, &work.measure))
            || FAILED(device->CreateSamplerState(&sampler, &work.linear_clamp))
            || FAILED(device->CreateBuffer(&sums, nullptr, &work.sums))
            || FAILED(device->CreateUnorderedAccessView(work.sums.Get(), &uav, &work.uav))
            || !target(width, height, DXGI_FORMAT_R8_UNORM, true, &work.current)
            || !target(width, height, DXGI_FORMAT_R8_UNORM, true, &work.previous)) return invalidate();
      }
      if (!trial.ready) {
        D3D11_BUFFER_DESC staging{.ByteWidth = (SUM_WORDS + 5) * sizeof(UINT), .Usage = D3D11_USAGE_STAGING,
                                  .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
        D3D11_QUERY_DESC event{D3D11_QUERY_EVENT, 0};
        if (FAILED(device->CreateBuffer(&staging, nullptr, &trial.staging))
            || FAILED(device->CreateQuery(&event, &trial.ready))) return invalidate();
      }
      cb.sources = {motion_width, motion_height, width, height};
      cb.picture_rect = displayed ? std::array<UINT, 4>{displayed->active.x, displayed->active.y,
                                                       displayed->active.width, displayed->active.height}
                                  : std::array<UINT, 4>{0, 0, graph.width, graph.height};
      cb.fill_tuning[0] = std::max(.25f, float(std::max(graph.width, graph.height)) / 3840.f);
      if (output->convention_known && !output->raw_includes_jitter) {
        cb.fill_tuning[2] = dx;
        cb.fill_tuning[3] = dy;
      }
      cb.grid = {width / spacing, height / spacing, spacing};
      cb.modes[3] = (compare ? trial.count : 0u);
      for (UINT i = 0; i < cb.modes[3]; ++i) {
        const auto candidate = profile.Decode(trial.readings[i], motion_width, motion_height);
        cb.hypothesis[i] = {candidate.biasX, candidate.biasY, candidate.scaleX * width / motion_width,
                            candidate.scaleY * height / motion_height};
        cb.flags[i] = {candidate.marker, candidate.flipped, candidate.curve};
        cb.grid[3] |= candidate.marker;
      }
      if (live && (orient || compare)) {
        other.sizes = {graph.width, graph.height};
        other.sources = {1, 1, width, height};
        other.grid = {cb.grid[0], cb.grid[1], cb.grid[2]};
        std::memcpy(other.fill_tuning, cb.fill_tuning, sizeof(cb.fill_tuning));
        if (paired_depth && orient) {
          const auto& second = live->other_depth;
          fields.depth = live->depth.key;
          fields.other_depth = second.key;
          other.sizes[2] = second.active.width;
          other.sizes[3] = second.active.height;
          other.origins[0] = second.active.x;
          other.origins[1] = second.active.y;
          other.flips[2] = 1;
          other.flips[3] = scene_depth::RawInverted(second.reversed);
        }
        const auto& runner = live->other_motion;
        if (compare && runner && runner.key && runner.key != identity[0] && runner.active.width && runner.active.height
            && !runner.surface.motion_encoding.Direct()) {
          other.truth[2] = runner.surface.motion_encoding.ShaderFlags();
          fields.Motion(other, profile, runner.key, runner.surface.format, runner.active.width,
                        runner.active.height, runner.active.x, runner.active.y);
        }
        if (fields.Alternative() && !work.other) {
          D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
          work.uav->GetDesc(&uav);
          uav.Buffer.FirstElement = SUM_WORDS / 2;
          uav.Buffer.NumElements = MOVER_OFFSET;  // Preserve the primary camera sum across the phase clear.
          if (FAILED(device->CreateUnorderedAccessView(work.sums.Get(), &uav, &work.other))) fields = {.frame = sequence_};
        }
      }
    }

    // As in the DX11 frontend, swap the full context rather than disturbing
    // the game's CB subranges, dynamic shader instances, UAV counters or OM.
    ComPtr<ID3DDeviceContextState> saved;
    immediate->SwapDeviceContextState(private_state_.Get(), &saved);
    context->UpdateSubresource(constants_.Get(), 0, nullptr, &cb, 0, 0);
    context->CSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    if (publish || use_depth) {
      ID3D11ShaderResourceView* views[]{(use_depth ? depth.Get() : nullptr), (publish ? velocity.Get() : nullptr)};
      ID3D11UnorderedAccessView* outputs[]{(use_depth ? depth_.uav.Get() : nullptr),
                                          (publish ? motion_.uav.Get() : nullptr),
                                          (publish ? coverage_.uav.Get() : nullptr),
                                          (count_pixels ? receipts_.View() : nullptr)};
      if (count_pixels) {
        constexpr UINT ZERO[4]{};
        context->ClearUnorderedAccessViewUint(receipts_.View(), ZERO);
      }
      context->CSSetShaderResources(0, 2, views);
      context->CSSetUnorderedAccessViews(0, 4, outputs, nullptr);
      context->CSSetShader(decode_.Get(), nullptr, 0);
      context->Dispatch((graph.width + 7) / 8, (graph.height + 7) / 8, 1);
      if (count_pixels) {
        ID3D11UnorderedAccessView* unused = nullptr;
        context->CSSetUnorderedAccessViews(3, 1, &unused, nullptr);
        receipts_.Submit(context);
      }
    }
    if (measure) {
      ID3D11UnorderedAccessView* writes[]{work.current.uav.Get(), work.uav.Get()};
      context->CSSetShaderResources(2, 1, scene.GetAddressOf());
      context->CSSetUnorderedAccessViews(2, 2, writes, nullptr);
      context->CSSetSamplers(0, 1, work.linear_clamp.GetAddressOf());
      context->CSSetShader(work.luma.Get(), nullptr, 0);
      context->Dispatch((cb.sources[2] + 7) / 8, (cb.sources[3] + 7) / 8, 1);
      if (compare || compare_phase || orient) {
        ID3D11UnorderedAccessView* unused = nullptr;
        context->CSSetUnorderedAccessViews(2, 1, &unused, nullptr);
        const bool paired = compare || compare_phase;
        ID3D11ShaderResourceView* views[]{(orient || movers ? depth.Get() : nullptr), (paired ? velocity.Get() : nullptr),
                                         nullptr, work.current.srv.Get(), (paired ? work.previous.srv.Get() : nullptr)};
        context->CSSetShaderResources(0, 5, views);
        context->CSSetShader(work.measure.Get(), nullptr, 0);
        context->Dispatch((cb.grid[0] + 7) / 8, (cb.grid[1] + 7) / 8, 1);
        context->CSSetUnorderedAccessViews(3, 1, &unused, nullptr);
        if (fields.Alternative()) {
          // Nexus also uses the start of the second half for the phase
          // comparison. Preserve only those five words when both run.
          if (compare_phase) {
            constexpr UINT START = SUM_WORDS / 2 * sizeof(UINT);
            const D3D11_BOX phase_words{START, 0, 0, START + 5 * sizeof(UINT), 1, 1};
            context->CopySubresourceRegion(trial.staging.Get(), 0, SUM_WORDS * sizeof(UINT), 0, 0, work.sums.Get(),
                                            0, &phase_words);
            constexpr UINT ZERO[4]{};
            context->ClearUnorderedAccessViewUint(work.other.Get(), ZERO);
          }
          context->UpdateSubresource(constants_.Get(), 0, nullptr, &other, 0, 0);
          ID3D11ShaderResourceView* second[]{fields.other_depth ? live->other_depth.view.Get() : nullptr,
                                             fields.count ? live->other_motion.view.Get() : nullptr};
          context->CSSetShaderResources(0, 2, second);
          context->CSSetUnorderedAccessViews(3, 1, work.other.GetAddressOf(), nullptr);
          context->Dispatch((cb.grid[0] + 7) / 8, (cb.grid[1] + 7) / 8, 1);
          context->CSSetUnorderedAccessViews(3, 1, &unused, nullptr);
        }
        context->CopySubresourceRegion(trial.staging.Get(), 0, 0, 0, 0, work.sums.Get(), 0, nullptr);
        trial.fields = fields;
        context->End(trial.ready.Get());
        trial.pending = true;
        trial.compared = compare;
        trial.mover_reading = movers ? measured : UINT32_MAX;
        trial.oriented = orient;
        trial.phase_signs = (compare_phase ? (dx > 0 ? 1u : 2u) | (dy > 0 ? 4u : 8u) : 0u);
      }
      std::swap(work.previous, work.current);
      work.history = (check_motion || phase_probe || seed ? sequence_ : 0);
    }
    // Do not retain the game's SRVs or a completed learning allocation.
    ID3D11ShaderResourceView* no_views[5]{};
    ID3D11UnorderedAccessView* no_writes[4]{};
    ID3D11SamplerState* no_sampler = nullptr;
    context->CSSetShaderResources(0, 5, no_views);
    context->CSSetUnorderedAccessViews(0, 4, no_writes, nullptr);
    context->CSSetSamplers(0, 1, &no_sampler);
    context->CSSetShader(nullptr, nullptr, 0);
    immediate->SwapDeviceContextState(saved.Get(), nullptr);
    if (use_depth) {
      output->depth = depth_.texture;
      output->depth_orientation_known = oriented;
      output->depth_flipped = oriented && flip.flipped;
    }
    if (publish) {
      output->camera_fill = fill && use_depth;
      output->receipt_queued = count_pixels;
      output->motion = motion_.texture;
      output->coverage = coverage_.texture;
#if defined(NR_NEXUS_DEV_CONTROL)
      output->motion_id = identity[0];
      output->object_input = reading.marker != 0;
      output->decoder = trial.learned.Decoder();
#endif
    }
    return proven;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11
