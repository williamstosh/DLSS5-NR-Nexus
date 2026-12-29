/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#include "scene_inputs_dx11.hpp"
#include "scene_depth_dx11.hpp"
#include "scene_motion_evidence_dx11.hpp"
#include "scene_unity_dx11.hpp"
#include "scene_candidates_dx11.hpp"
#include "scene_family_dx11.hpp"
#include "scene_rule_dx11.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/creation_policy.h"
#include "../third_party/mfg-unlocker/source/native/scene_feed/scene_graph.h"

#if defined(NR_NEXUS_DEV_CONTROL)
#include <nlohmann/json.hpp>
#endif

namespace renodx::addons::dlss5::scene_feed::dx11::discovery {

namespace graph = ::scene_feed::graph;
namespace policy = ::scene_feed::live_policy;

// Keep the generation that was written, not a borrowed game reference. Queries
// for a previous picture are limited to the immediately preceding application
// frame. In particular a clear is a write but never a source of history.
struct Use {
  graph::Id id = 0;
  uint32_t order = 0, draws = 0, rank = 0;
  uint32_t width = 0, height = 0, x = 0, y = 0;
  bool depth = false, conflicting = false, cut = false;
  std::optional<bool> direction;
  bool live_depth = false, with_color = false, directed_motion = false;
  graph::Id partner = 0, camera_depth = 0;
  ProgramWrite produced;
#if defined(NR_NEXUS_DEV_CONTROL)
  database::RuleUse directed;

  void ReadBy(database::RuleUse rule) noexcept {
    // Multiple shader declarations may refer to this same image. The
    // display walk proves the resource, not which conflicting declaration.
    if (directed.method == database::RuleUse::Method::NONE) directed = rule;
    else if (directed != rule) directed.layout = 0;
  }
#endif
  policy::DepthUse attachment;
  uint32_t kept_rank = 0, kept_draws = 0;

  uint64_t Key() const noexcept { return partner ? std::min(id, partner) : id; }
};

struct Writes {
  std::array<Use, 512> table{};

  Use* Find(graph::Id id) noexcept {
    if (!id) return nullptr;
    for (size_t i = 0; i < table.size(); ++i) {
      auto& entry = table[(id + i) % table.size()];
      if (!entry.id || entry.id == id) return &entry;
    }
    return nullptr;
  }
};

struct Geometry {
  std::array<Surface, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> colors{};
  Surface depth;
  D3D11_VIEWPORT viewport{};
  std::optional<bool> depth_reversed;
  bool color_bound = false;
  bool depth_writable = false;
};

// MFG Unlocker live_d3d11.cpp, DepthOf and VelocityOf. Array views
// name their first slice. A clear can cover further slices of the same mip.
struct TargetView {
  UINT mip = 0, slice = 0, count = 1;

  bool Read(const D3D11_DEPTH_STENCIL_VIEW_DESC& desc) noexcept {
    switch (desc.ViewDimension) {
      case D3D11_DSV_DIMENSION_TEXTURE2D:
        mip = desc.Texture2D.MipSlice;
        return true;
      case D3D11_DSV_DIMENSION_TEXTURE2DARRAY:
        mip = desc.Texture2DArray.MipSlice;
        slice = desc.Texture2DArray.FirstArraySlice;
        count = desc.Texture2DArray.ArraySize;
        return true;
      case D3D11_DSV_DIMENSION_TEXTURE2DMS: return true;
      case D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY:
        slice = desc.Texture2DMSArray.FirstArraySlice;
        count = desc.Texture2DMSArray.ArraySize;
        return true;
      default: return false;
    }
  }

  bool Read(const D3D11_RENDER_TARGET_VIEW_DESC& desc) noexcept {
    switch (desc.ViewDimension) {
      case D3D11_RTV_DIMENSION_TEXTURE2D:
        mip = desc.Texture2D.MipSlice;
        return true;
      case D3D11_RTV_DIMENSION_TEXTURE2DARRAY:
        mip = desc.Texture2DArray.MipSlice;
        slice = desc.Texture2DArray.FirstArraySlice;
        return true;
      case D3D11_RTV_DIMENSION_TEXTURE2DMS: return true;
      case D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY:
        slice = desc.Texture2DMSArray.FirstArraySlice;
        return true;
      default: return false;
    }
  }
};

// A D3D11 view and its resource description are immutable. The view owns the
// metadata for exactly its lifetime. Never retain a pointer or a game reference.
struct ViewReader {
  static constexpr GUID KEY = {0x18e5b80d, 0xaab4, 0x48cb, {0x87, 0xd8, 0x5f, 0x33, 0xef, 0xe7, 0x55, 0x4a}};
  struct Saved {
    uint32_t width, height;
    Surface surface;
  };
  bool reuse = false;
  uint64_t hits = 0;
  // State::CollectReads in MFG Unlocker v1.8.2 live_d3d11.cpp (MIT,
  // Copyright (c) 2026 Michael Robles) follows 2D images. A null SRV, a
  // buffer or a volume LUT cannot alias such an image. Other omissions
  // still break the path, and any omission rules out replacing this pass.
  uint32_t auxiliary = 0;
  bool missing_image = false;

  template <class Desc, class View, class Dimension>
  bool Read(View* view, Dimension dimension, const Frame& frame, uint32_t slot, Surface* surface,
            ComPtr<ID3D11Texture2D>* texture = nullptr) noexcept {
    bool absent = false;
    if (reuse) {
      Saved saved{};
      UINT size = sizeof(saved);
      const HRESULT result = view->GetPrivateData(KEY, &size, &saved);
      absent = result == DXGI_ERROR_NOT_FOUND;
      if (SUCCEEDED(result) && size == sizeof(saved) && saved.width == frame.width && saved.height == frame.height
          && saved.surface.id) {
        if (texture) {
          ComPtr<ID3D11Resource> resource;
          view->GetResource(&resource);
          if (!resource || FAILED(resource.As(texture))) return false;
        }
        *surface = saved.surface;
        surface->slot = slot;
        ++hits;
        return true;
      }
    }
    Desc desc{};
    view->GetDesc(&desc);
    constexpr bool depth = std::is_same_v<Desc, D3D11_DEPTH_STENCIL_VIEW_DESC>;
    constexpr bool color = std::is_same_v<Desc, D3D11_RENDER_TARGET_VIEW_DESC>;
    TargetView selection;
    if constexpr (depth) {
      if ((desc.Flags & D3D11_DSV_READ_ONLY_DEPTH) || !selection.Read(desc)) return false;
    } else if constexpr (color) {
      if (!selection.Read(desc)) {
        if (desc.ViewDimension == D3D11_RTV_DIMENSION_BUFFER || desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE1D
            || desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE1DARRAY
            || desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE3D) ++auxiliary;
        return false;
      }
    } else if (desc.ViewDimension != dimension) {
      if constexpr (std::is_same_v<Desc, D3D11_SHADER_RESOURCE_VIEW_DESC>) {
        switch (desc.ViewDimension) {
          case D3D11_SRV_DIMENSION_BUFFER:
          case D3D11_SRV_DIMENSION_BUFFEREX:
          case D3D11_SRV_DIMENSION_TEXTURE1D:
          case D3D11_SRV_DIMENSION_TEXTURE1DARRAY:
          case D3D11_SRV_DIMENSION_TEXTURE3D:
            ++auxiliary;
            break;
          default:
            break;
        }
      } else if constexpr (std::is_same_v<Desc, D3D11_UNORDERED_ACCESS_VIEW_DESC>) {
        if (desc.ViewDimension == D3D11_UAV_DIMENSION_BUFFER || desc.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE1D
            || desc.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE1DARRAY
            || desc.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE3D) ++auxiliary;
      }
      return false;
    }
    if constexpr (std::is_same_v<Desc, D3D11_SHADER_RESOURCE_VIEW_DESC>) {
      selection.mip = desc.Texture2D.MostDetailedMip;
    } else if constexpr (!depth && !color) {
      selection.mip = desc.Texture2D.MipSlice;
    }
    ComPtr<ID3D11Texture2D> temporary;
    if (!texture) texture = std::addressof(temporary);
    if (!internal::ReadSurface(view, frame, slot, selection.mip, desc.Format, surface, texture,
                               depth || color, selection.slice)) return false;
    if (absent && surface->id) {
      const Saved saved{frame.width, frame.height, *surface};
      view->SetPrivateData(KEY, sizeof(saved), &saved);
    }
    return true;
  }
};

// The pass is still provisional when it runs. Only the final walk from this
// application's displayed texture can authorize fields from that invocation.
struct DisplayProof {
  Frame frame;
  uint32_t pass_index = 0;
  uint64_t shader_generation = 0, layout = 0;
  graph::Id color_id = 0, history_id = 0, output_id = 0;
  bool confirmed = false;
  uint64_t independent_depth = 0;
  uint64_t other_depth = 0, motion = 0, other_motion = 0;
  ComPtr<ID3D11Texture2D> before_ui;
  bool unity_motion = false;
  uint32_t scale_pass = 0, scene_width = 0, scene_height = 0, camera_event = 0;
  uint64_t layer_layout = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t motion_key = 0, depth_key = 0;
  database::RuleUse motion_rule, depth_rule;

  template <class Fields>
  void Attach(Fields& fields) const noexcept {
    if (fields.frame.sequence != frame.sequence || fields.frame.epoch != frame.epoch) return;
    if (motion_key && fields.motion && fields.motion_id == motion_key) fields.rules.motion = motion_rule;
    if (depth_key && fields.depth && fields.depth_id == depth_key) fields.rules.depth = depth_rule;
  }
#endif

  template <class Fields>
  bool Matches(const Fields& fields) const noexcept {
    return confirmed && frame.sequence == fields.frame.sequence && frame.epoch == fields.frame.epoch
           && frame.width == fields.frame.width && frame.height == fields.frame.height
           && pass_index == fields.pass_index && shader_generation == fields.shader_generation && layout == fields.layout
           && (!fields.color_id || color_id == fields.color_id) && (!fields.history_id || history_id == fields.history_id)
           && (!fields.output_id || output_id == fields.output_id);
  }
};

// An effect can sample the previous scene colour without keeping its own
// history. Describe() cannot distinguish that from two independent temporal
// stages using the bindings of just one frame.
struct TemporalPass {
  size_t step = 0;
  uint64_t pipeline = 0, signature = 0, depth = 0, motion = 0;
  uint32_t pass = 0, owner = UINT32_MAX;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool qualified = false;
  graph::Outputs outputs;
};

struct TemporalFrame {
  static constexpr uint32_t CAPACITY = 8;
  std::array<TemporalPass, CAPACITY> passes{};
  uint32_t count = 0;
  bool overflow = false;
};

#if defined(NR_NEXUS_DEV_CONTROL)
struct CommandCounts {
  uint64_t draw = 0, indexed = 0, dispatch = 0, secondary = 0, other = 0;

  const char* Add(reshade::api::indirect_command type, bool execute) noexcept {
    if (execute) {
      ++secondary;
      return "secondary";
    }
    using Type = reshade::api::indirect_command;
    switch (type) {
      case Type::draw: ++draw; return "draw";
      case Type::draw_indexed: ++indexed; return "draw_indexed";
      case Type::dispatch: ++dispatch; return "dispatch";
      default: ++other; return "other";
    }
  }
};

// Displayed-frame evidence from MFG Unlocker v1.8.2 live_d3d11.cpp,
// State::Displayed. Copyright (c) 2026 Michael Robles (MIT).
// Retain one finished frame across retry intervals, without game references.
struct ProbeSummary {
  Frame frame;
  CommandCounts commands;
  const char* first_command = "";
  bool before_probe = false;
  uint32_t probes = 0, pass = 0, shader = 0;
  uint32_t taa_srvs = 0, globals_registers = 0, view_registers = 0;
  uint32_t auxiliary = 0, gaps = 0, gap_pass = 0, gap_shader = 0;
  const char* gap_reason = "";
  bool compute = false, history = false, depth = false, motion = false, layout = false;
  bool accepted = false, confirmed = false;
  size_t steps = 0;
  uint32_t candidates = 0, visited = 0, temporal = 0, others = 0, partial = 0, leading_depths = 0;
  bool incomplete = false, motion_tied = false;
  const char* reason = "";
  uint32_t displayed_slot = 0;
  uint64_t pipeline = 0;

  struct Temporal {
    uint32_t pass = 0, shader = 0, pictures = 0, histories = 0, outputs = 0;
    uint32_t width = 0, height = 0, format = 0, previous_pass = 0;
    bool compute = false, qualified = false, stable = false, self = false, other = false;
  };
  std::array<Temporal, TemporalFrame::CAPACITY> temporal_candidates{};
  uint32_t recorded = 0;

  nlohmann::json TemporalCandidates() const {
    auto result = nlohmann::json::array();
    for (uint32_t i = 0; i < recorded; ++i) {
      const auto& item = temporal_candidates[i];
      result.push_back({{"pass", item.pass}, {"shader", item.shader}, {"stage", item.compute ? "cs" : "ps"},
                        {"pictures", item.pictures}, {"histories", item.histories}, {"outputs", item.outputs},
                        {"width", item.width}, {"height", item.height}, {"format", item.format},
                        {"previous_pass", item.previous_pass}, {"self_feedback", item.self},
                        {"stable", item.stable}, {"qualified", item.qualified}, {"other", item.other}});
    }
    return result;
  }
};
#endif

// One instance per observed immediate-context stream. The upstream graph
// traces the displayed image backwards. Only the binding adapter lives here.
class Tracker {
 public:
  graph::Discovery scene;
  Frame frame;
  uint32_t candidates = 0;
  bool accepted = false;
  bool finished = false;
  DisplayProof proof;
  DepthSource depth_source;
  std::unique_ptr<DepthSource> probe_depth;
  uint64_t next_depth = 0;
  MotionCandidates velocity;
  graph::Evidence hinted_motion, hinted_depth;
  uint64_t audited = 0;
  // Follows the lifetime of scene.feedback's last motion proof. A decoder
  // reusing a known convention did not independently verify the SRV slot.
  uint64_t measured_motion_key = 0;

  DepthSource& SelectedDepth() noexcept {
    return probe_depth && proof.independent_depth == probe_depth->Selected() ? *probe_depth : depth_source;
  }

  const DepthSource& SelectedDepth() const noexcept {
    return probe_depth && proof.independent_depth == probe_depth->Selected() ? *probe_depth : depth_source;
  }

  void BindDepth(const Surface& surface, const ComPtr<ID3D11Texture2D>& texture) noexcept {
    depth_source.Bind(surface, texture, frame);
    if (probe_depth && depth_source.Selected() != surface.id) probe_depth->Bind(surface, texture, frame);
  }

  void EndDepth(ID3D11DeviceContext* context, uint64_t target, const float* clear, bool discard,
                ID3D11Texture2D* saved) noexcept {
    depth_source.Overwrite(context, target, clear, discard, saved);
    if (probe_depth) probe_depth->Overwrite(context, target, clear, discard, saved);
  }
  std::unique_ptr<UnitySceneSource> unity;

  void CaptureUnity(ID3D11DeviceContext* context) noexcept {
    if (!unity || unity->seen || finished) return;
    unity->Capture(context, frame, writes_[current_], scene.trace.Size());
    if (unity->seen) {
      unity->scale_depth = depth_source.EndCamera(context);
      unity->ReleaseTargets();
    }
  }
  bool depth_visible = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  ProbeSummary summary;
#endif

  void Begin(Frame next, bool need_depth = false, bool need_camera = false, bool need_motion = false) noexcept {
    depth_source.Begin(need_depth, need_camera);
    velocity.Begin(need_motion);
    hinted_motion = hinted_depth = {};
    audited = 0;
    if (!need_depth || !next_depth || next_depth == depth_source.Expected()) {
      probe_depth.reset();
    } else {
      if (!probe_depth) probe_depth.reset(new (std::nothrow) DepthSource{});
      if (probe_depth) {
        probe_depth->Begin(true, need_camera);
        probe_depth->Expect(next_depth);
        // One GPU/CPU constant mirror, two independent draw tallies.
        if (probe_depth->vertex && depth_source.vertex) probe_depth->vertex->shared = &depth_source.vertex->buffers;
      }
    }
    next_depth = 0;
    depth_visible = false;
    if (!finished || frame.epoch != next.epoch || frame.sequence + 1 != next.sequence
        || frame.width != next.width || frame.height != next.height || scene.last.incomplete) {
      temporal_[current_].count = 0;
    }
    frame = next;
    current_ ^= 1;
    temporal_[current_].count = 0;
    temporal_[current_].overflow = false;
    writes_[current_].table.fill({});
    order_ = peer_order_ = 0;
    accepted = finished = false;
    selected_rules_ = UINT32_MAX;
    stretch_ = Stretch::NONE;
    proof = {};
#if defined(NR_NEXUS_DEV_CONTROL)
    summary = {.frame = next};
#endif
  }

  // Only a depth pass without a color edge uses the Present interval
  // as its association. Keep the graph for resources linked to this output.
  void PeerPresent() noexcept { peer_order_ = order_; }

  void Draw(const Geometry& bindings, uint32_t count) noexcept {
    if (!count) return;
    graph::Step step;
    step.preserves = true;
    for (const auto& color : bindings.colors) {
      if (!color.id || !policy::SceneSized(color.width, color.height, frame.width, frame.height)) continue;
      step.Write(color.id);
      Written(color, count, false, bindings.viewport, bindings.depth_writable ? bindings.depth.id : 0);
    }
    const auto& depth = bindings.depth;
    if (depth.id && policy::DepthFormat(depth.format)
        && policy::SceneSized(depth.width, depth.height, frame.width, frame.height)) {
      step.depth = depth.id;
      step.Write(depth.id);
      Written(depth, count, true, bindings.viewport);
      if (depth_source.enabled && (bindings.depth_writable || bindings.depth_reversed)) {
        auto* use = writes_[current_].Find(depth.id);
        if (!use) return;
        // ALWAYS can write valid Z without identifying its convention. A
        // directional comparison can supplement a missing or ambiguous clear.
        if (bindings.depth_reversed) {
          if (use->direction && use->direction != bindings.depth_reversed) use->conflicting = true;
          else use->direction = bindings.depth_reversed;
        }
        if (!use->conflicting) {
          use->attachment = {depth.id, use->attachment.draws + count, use->width, use->height};
          use->live_depth = true;
          use->with_color |= bindings.color_bound || step.writes > 1;
        }
        const policy::SceneRegion region{use->width, use->height,
                                         use->width != depth.width || use->height != depth.height, use->x, use->y};
        depth_source.Draw(depth, count, use->direction, !use->conflicting, region);
        if (probe_depth) probe_depth->Draw(depth, count, use->direction, !use->conflicting, region);
      }
    }
    scene.trace.Record(step);
  }

  void Transfer(graph::Id dst, graph::Id src, graph::Kind kind, const float* clear_depth = nullptr) noexcept {
    if (!dst || dst == src) return;
    if (dst == proof.output_id) stretch_ = Stretch::NONE;
    if (unity) unity->Overwrite(dst);
    if (unity && unity->request.Scale()) unity->path.Write(dst, kind == graph::Kind::Copy ? src : 0);
    scene.trace.Transfer(dst, src, kind);
    auto* use = writes_[current_].Find(dst);
    if (!use) return scene.trace.Invalidate("write_capacity");
    Use next{.id = dst, .order = src ? ++order_ : 0};
    if (kind == graph::Kind::Copy && src) {
      if (const auto* source = writes_[current_].Find(src); source && source->id == src && source->order) {
        next.produced = source->produced;
        if (next.produced.motion != database::State::UNKNOWN || next.produced.depth != database::State::UNKNOWN) {
          next.draws = source->draws;
          next.direction = source->direction;
        }
      }
    }
    // A later clear removes the active binding history. An earlier saved
    // segment can still be linked to the color the application displayed.
    next.attachment = use->attachment;
    // A frame-ending clear is common. Keep the draw vote even before
    // selection, or a target cleared every frame could never be learned.
    if (velocity.enabled && (use->rank || use->kept_rank)) {
      next.kept_rank = use->rank ? use->rank : use->kept_rank;
      next.kept_draws = std::max(use->draws, use->kept_draws);
    }
    next.with_color = use->with_color;
    if (clear_depth) next.direction = scene_depth::FromClear(*clear_depth, use->direction);
    *use = next;
  }

  void Record(Pass* pass, bool preserves = false, const ViewReader* reader = nullptr,
              const ProgramRoles* resolved = nullptr, const Resources* resources = nullptr) noexcept {
    if (!pass->output_count || pass->output_count > graph::kWrites) return;
    std::array<policy::EffectRead, graph::kReads> reads{};
    std::array<policy::EffectWrite, graph::kWrites> writes{};
    std::array<uint32_t, graph::kReads> indices{};
    bool whole[graph::kWrites]{};
    uint32_t count = 0, vector = graph::kReads;
    const bool missing = pass->other_views && (!reader || !reader->auxiliary || reader->missing_image);
    const bool unknown_shader = !pass->shader.reflected && (!reader || pass->input_count);
    bool clipped = missing || unknown_shader;
    auto& role = pass->graph;
    role = {};
    auto known = (resolved ? *resolved : ProgramRoles::Read(pass));
    role.output = known.output;
    role.color = known.color;
    role.history = known.history;
    const auto writer = [&](uint32_t index) -> Use* {
      if (index >= pass->input_count) return nullptr;
      const auto id = pass->inputs[index].id;
      auto* use = writes_[current_].Find(id);
      return use && use->id == id && use->order && use->draws ? use : nullptr;
    };
    const auto bind_motion = [&](uint32_t i, Use* use) {
      if (!use || use->depth || scene.feedback.Rejected(use->Key(), frame.sequence)) return false;
      const auto& surface = pass->inputs[i];
      // A declared four-channel velocity image is not a general color
      // candidate. The shader's typed view supplies its actual encoding.
      if (!use->rank) use->rank = policy::VelocityRank(MotionReadingFormat(surface.format));
      return true;
    };
    if (!bind_motion(known.motion, writer(known.motion))) known.motion = UINT32_MAX;
    if (auto* use = writer(known.unsupported_motion)) {
      use->rank = use->kept_rank = 0;
    }
    const auto bind_depth = [&](uint32_t i, Use* use, const ProgramRoles::DepthAttachment* dsv = nullptr) {
      if (!use || use->conflicting) return false;
      const auto& surface = dsv ? dsv->surface : pass->inputs[i];
      const bool packed = surface.depth_encoding != DepthEncoding::DEVICE;
      bridge::SceneProjection pose;
      DepthImage::Transform pair;
      if (surface.depth_encoding == DepthEncoding::LINEAR_X && resources && resources->constant_program) {
        // Separate depth linearization has no same-draw DSV. Use only the
        // current VP in the consuming pass's actual constant buffer range.
        const auto& binding = resources->constant_program->Get(database::Field::CAMERA);
        std::array<float, 16> vp;
        if (internal::PassConstants(*pass, *resources).Read(binding, 1, &vp)) {
          const auto camera = policy::SceneCameraAt(vp.data(), 16, 0, true, surface.width, surface.height);
          if (camera.found && !camera.turnOnly) {
            std::copy_n(camera.viewProjection, vp.size(), pose.world_to_clip.begin());
            const auto coefficients = DepthFromW(pose, surface.depth_encoding);
            if (!coefficients[1]) return false;
            use->direction = coefficients[1] > 0.f;
          }
        }
      } else if (!packed && !dsv && i == known.depth && resources && resources->constant_program) {
        const auto& binding = resources->constant_program->Get(database::Field::CAMERA);
        pose = internal::PassConstants(*pass, *resources).RelativeProjection(binding, &pair);
      } else if (packed) {
        // A linear MRT or packed alpha needs the projection of the geometry
        // that wrote this exact plane. A later unrelated DSV cannot supply it.
        const auto* owner = writes_[current_].Find(use->camera_depth);
        if (owner && owner->depth && !owner->conflicting && owner->id == use->camera_depth) {
          pose = depth_source.CurrentCamera(owner->id);
          if (pose) use->direction = owner->direction;
        }
      }
      if (packed && !pose) return false;
      const auto* texture = dsv ? std::addressof(dsv->texture) : resources ? std::addressof(resources->inputs[i]) : nullptr;
      if (depth_source.enabled && texture && *texture) {
        auto* source = &depth_source;
        if (source->Selected() && source->Selected() != use->id) {
          if (!probe_depth) {
            probe_depth.reset(new (std::nothrow) DepthSource{});
            if (probe_depth) probe_depth->Begin(true);
          }
          source = probe_depth.get();
        }
        if (!use->depth) {
          use->width = surface.width;
          use->height = surface.height;
        }
        if (source && source->NeedsResource()) {
          const bool part = use->width != surface.width || use->height != surface.height;
          source->Sampled(surface, *texture, use->draws, use->direction,
                          {use->width, use->height, part, use->x, use->y}, pose);
        }
        if (source && source->Selected() == use->id) {
          if (!packed && (pose || pair)) source->SampledCamera(pose, pair);
          if (!use->attachment.draws) {
            use->live_depth = true;
            use->attachment = {use->id, use->draws, use->width, use->height};
          }
        } else if (packed) {
          return false;
        }
      }
      return true;
    };
    if (!bind_depth(known.depth, writer(known.depth))) known.depth = UINT32_MAX;
    const auto& viewport = pass->viewport;
    const auto& first = pass->outputs[0];
    const bool fill = stretch_ != Stretch::NONE && !pass->compute && !first.slot && !first.mip
                      && first.width == frame.width && first.height == frame.height
                      && viewport.TopLeftX == 0 && viewport.TopLeftY == 0
                      && viewport.Width == float(frame.width) && viewport.Height == float(frame.height);
    const Use* depth = nullptr;
    Use* motion = nullptr;
    const bool temporal_vectors = ::scene_feed::engine_motion::FromTemporalPass(frame.family);
    const auto partner = temporal_vectors ? internal::TemporalPartner(*pass, &role.color) : UINT32_MAX;
    bool multiple_motion = false, multiple_depth = false;
    graph::Evidence produced_motion, produced_depth, produced_history;
    uint32_t bound_color = graph::kReads, bound_history = graph::kReads;
    uint32_t bound_depth = graph::kReads, bound_motion = graph::kReads;
    for (uint32_t i = 0; i < pass->input_count; ++i) {
      const auto& input = pass->inputs[i];
      if (!input.id || input.mip) {
        clipped = true;
        continue;
      }
      if (fill && input.id == proof.output_id && role.stretch_input == UINT32_MAX) {
        role.stretch_input = i;
        role.stretch = stretch_;
      }
      auto* current = writes_[current_].Find(input.id);
      auto* previous = writes_[current_ ^ 1].Find(input.id);
      // NoteTemporalVectors uses the actual pair read by the PS. Its
      // compute writer can be smaller than the graph's picture range
      // (half of a low-resolution scene). Do not invent a geometry edge.
      if (partner != UINT32_MAX && !input.slot && current && !current->id) {
        current->id = input.id;
        current->draws = 1;
        current->rank = policy::VelocityRank(input.format);
      }
      const bool written = current && current->id == input.id;
      // A producer slot identifies a write, not an SRV. Locate a unique
      // matching read of this generation in the existing dependency walk.
      if (written && current->order && current->draws && input.samples == 1) {
        using enum database::State;
        const auto& source = current->produced;
        if (known.motion == UINT32_MAX && i != known.unsupported_motion
            && (source.motion != UNKNOWN || i == known.hint_motion) && input.motion_encoding.Supported(input.format)) {
          if (source.motion == CONFIRMED) produced_motion.Consider(i + 1, 1);
          else if (bind_motion(i, current)) {
            hinted_motion.Consider(current->Key(), 1);
            if (velocity.enabled && resources) velocity.Bind(input, resources->inputs[i], current->Key());
          }
        }
        if (known.depth == UINT32_MAX && input.kind == Kind::DEPTH
            && (source.depth != UNKNOWN || i == known.hint_depth)) {
          if (source.depth == CONFIRMED) produced_depth.Consider(i + 1, 1);
          else if (bind_depth(i, current)) hinted_depth.Consider(input.id, 1);
        }
      } else if (!written && previous && previous->id == input.id && previous->order
                 && previous->produced.history != database::State::UNKNOWN && policy::PictureFormat(input.format)) {
        produced_history.Consider(i + 1, previous->produced.history == database::State::CONFIRMED ? 2 : 1);
      }
      const bool vectors = (known.motion != UINT32_MAX ? i == known.motion
          : written && current->rank && current->draws && policy::VelocityRank(input.format)
              && !::scene_feed::engine_motion::NeverVelocity(frame.family, input.format)
              && (!temporal_vectors || input.slot == 0));
      if (vectors) {
        if (motion) multiple_motion = true;
        motion = current;
        role.motion = i;
      }
      if (known.depth != UINT32_MAX ? i == known.depth : written && current->depth && input.kind == Kind::DEPTH) {
        if (depth) multiple_depth = true;
        depth = current;
        role.depth = i;
      }
      // The depth and stencil planes can be bound at different registers.
      uint32_t at = 0;
      while (at < count && reads[at].id != input.id) ++at;
      if (i == known.color && written && current->order) bound_color = at;
      if (i == known.history) bound_history = at;
      if (i == known.depth) bound_depth = at;
      if (i == known.motion) bound_motion = at;
      if (at != count) continue;
      if (count == reads.size()) {
        clipped = true;
        break;
      }
      indices[count] = i;
      if (vectors) {
        vector = count;
      }
      reads[count++] = {.id = input.id, .width = input.width, .height = input.height, .format = input.format,
                        .vectors = vectors, .drawn = written && current->order != 0,
                        .drawnBefore = !written && previous && previous->id == input.id && previous->order != 0,
                        .order = written ? current->order : 0};
    }
    const auto edge = [&](uint32_t i) {
      if (i < pass->input_count) {
        const auto id = pass->inputs[i].id;
        for (uint32_t at = 0; at < count; ++at) {
          if (reads[at].id == id) return at;
        }
      }
      return count;
    };
    if (const auto selected = produced_motion.Winner()) {
      const auto i = static_cast<uint32_t>(selected - 1);
      auto* use = writer(i);
      if (const auto at = edge(i); at < count && bind_motion(i, use)) {
        motion = use;
        role.motion = i;
        multiple_motion = false;
        bound_motion = vector = at;
        for (uint32_t r = 0; r < count; ++r) reads[r].vectors = r == at;
      }
    }
    if (const auto selected = produced_depth.Winner()) {
      const auto i = static_cast<uint32_t>(selected - 1);
      auto* use = writer(i);
      if (const auto at = edge(i); at < count && bind_depth(i, use)) {
        depth = use;
        role.depth = i;
        multiple_depth = false;
        bound_depth = at;
      }
    }
    if (bound_history >= count && produced_history.Winner()) {
      const auto i = static_cast<uint32_t>(produced_history.Winner() - 1);
      if (produced_history.score == 2 && scene.last.outputs.Has(pass->inputs[i].id)) {
        bound_history = edge(i);
      } else if (known.hint_history == UINT32_MAX) {
        known.hint_history = i;
      }
    }
    const bool multiple = multiple_motion || multiple_depth;
    for (uint32_t i = 0; i < pass->output_count; ++i) {
      const auto& out = pass->outputs[i];
      writes[i] = {out.id, out.width, out.height, out.format};
      whole[i] = out.id && !out.mip;
      clipped |= !whole[i];
    }
    auto step = graph::Describe(pass->compute, pass->shader.generation, reads.data(), count,
                                writes.data(), pass->output_count, !pass->compute);
    if (bound_depth < count) step.directedDepth = static_cast<uint8_t>(bound_depth);
    if (const auto* dsv = known.attachment; dsv && bound_depth >= count) {
      const auto id = dsv->surface.id;
      auto* use = writes_[current_].Find(id);
      // This is the OM depth dependency of a real draw. It is neither
      // an SRV nor another geometry write, and never occupies a t slot.
      uint8_t at = 0;
      while (at < step.reads && step.read[at] != id) ++at;
      if (at < graph::kReads && use && use->id == id && use->depth && use->order && use->draws
          && bind_depth(UINT32_MAX, use, dsv)) {
        step.Read(id);
        if (dsv->state == database::State::CONFIRMED) {
          step.directedDepth = at;
#if defined(NR_NEXUS_DEV_CONTROL)
          use->ReadBy(known.depth_rule);
#endif
        } else {
          hinted_depth.Consider(id, 1);
        }
      }
    }
    if (bound_motion < count) step.directedMotion = static_cast<uint8_t>(bound_motion);
    if (known.output < pass->output_count) {
      step.directedOutput = static_cast<uint8_t>(known.output);
      // A companion mask or history MRT is still written by the game.
      // It does not change the location of the declared output.
      if (bound_color < count && bound_history < count && reads[bound_history].drawnBefore) step.other = false;
    }
    // DispatchIndirect exposes the bindings, not the dispatch extent. Follow
    // its dependencies without treating the pass as a substitution point.
    if (pass->compute && !pass->groups[2]) step.temporal = false;
    if (missing) step.other = true;
    bool adjacent = !temporal_vectors;
    if (step.temporal && temporal_vectors) {
      if (!motion || multiple || step.clipped || step.other || preserves || clipped || partner == UINT32_MAX
          || pass->inputs[role.motion].slot != 0) {
        step.other = true;
      } else {
        const auto id = pass->inputs[partner].id;
        const auto* written = writes_[current_].Find(id);
        const auto* prior = writes_[current_ ^ 1].Find(id);
        // Dunia alternates two vector textures. Preserve both generations,
        // and reject any write to t1 or another use of t0 in this picture.
        if (!written || written->id || motion->partner) {
          scene.trace.Invalidate("ambiguous_vector_pair");
          step.other = true;
        } else {
          // Dunia binds four or five textures on different frames.
          // Keep every edge for display and history, but identify the
          // layout by its stable vector pair and picture, as in GameEffectDraw.
          policy::EffectRead primary[3]{};
          for (UINT r = 0; r < count; ++r) {
            const auto slot = pass->inputs[indices[r]].slot;
            if (slot < std::size(primary)) primary[slot] = reads[r];
          }
          step.shape = graph::Describe(false, step.pipeline, primary, 3, writes.data(), pass->output_count, true).shape;
          role.motion_previous = partner;
          motion->partner = id;
          adjacent = prior && prior->id == id && prior->partner == motion->id;
        }
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (motion && bound_motion < count) {
      motion->ReadBy(known.motion == role.motion ? known.motion_rule : motion->produced.motion_rule);
    }
    if (depth && bound_depth < count) {
      if (auto* read = writer(role.depth)) {
        read->ReadBy(known.depth == role.depth ? known.depth_rule : depth->produced.depth_rule);
      }
    }
#endif
    if (motion && bound_motion < count) {
      motion->directed_motion = true;
      if (velocity.enabled && resources) {
        velocity.Bind(pass->inputs[role.motion], resources->inputs[role.motion], motion->Key());
      }
    }
    step.clipped |= clipped;
    step.preserves = preserves;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (summary.probes) {
      if (reader) summary.auxiliary += reader->auxiliary;
      if (step.clipped && !summary.gaps++) {
        summary.gap_pass = pass->index;
        summary.gap_shader = pass->shader.crc32;
        summary.gap_reason = missing ? "image_view" : unknown_shader ? "shader"
                             : count == graph::kReads ? "capacity" : "mip_or_identity";
      }
    }
#endif
    const size_t at = scene.trace.Size();
    scene.trace.Record(step);
    const bool tracked = motion && !step.other && !step.clipped && step.temporal && step.pipeline;
    const bool identify = tracked && !multiple && !preserves;
    const bool remember = tracked && at < scene.trace.Size();
    uint64_t signature = 0;
    BindingLayout layout;
    if (identify || remember) {
      // Describe hashes relative scale. Feedback also needs exact extents,
      // including the TAAU grid. Keep those out of the persistent layout.
      signature = graph::Mix(step.shape, step.preserves);
      layout = BindingLayout::Visit(*pass, identify, [&](const Surface& surface, uint64_t binding) {
        signature = graph::Mix(signature, (uint64_t(surface.width) << 32) | surface.height);
        signature = graph::Mix(signature, binding);
      });
    }
    if (identify) {
      const auto& picture = pass->inputs[temporal_vectors ? role.color : role.motion];
      const auto* z = depth ? &pass->inputs[role.depth] : nullptr;
      // Discovery votes for the displayed pipeline and motion independently
      // of depth. A pass can carry both color histories and never sample Z.
      // Retain the joint test for publishing Z and for engine substitution.
      const bool paired = z && z->width == picture.width && z->height == picture.height
                          && !depth->conflicting && (bound_depth < count || depth->draws >= policy::kMinSceneDraws)
                          && scene.Depth() == depth->id
                          && scene.Accepts(step, depth->id, motion->Key());
      const bool traced = paired || (scene.Layout() == step.shape && scene.last.pipeline == step.pipeline
                                     && scene.last.outputs.Feeds(step) && scene.MotionFits(motion->Key()));
      // MFG Unlocker v1.8.2 GameEffectDraw / ApplyEffect (MIT, Michael Robles).
      // A direct screen draw can read more than one current picture and
      // write its own history next to the screen. Use the traced screen slot.
      const auto slot = (known.output < pass->output_count ? known.output
                         : traced && scene.last.displayedSlot < pass->output_count ? scene.last.displayedSlot : 0u);
      const auto& out = pass->outputs[slot];
      TemporalBindings* bindings = nullptr;
      uint32_t hinted_picture = count, history = count;
      const auto feedback = [&](uint32_t i) {
        const auto& value = reads[i];
        return value.drawnBefore && value.width == out.width && value.height == out.height
            && policy::PictureFormat(value.format) && scene.last.outputs.Has(value.id);
      };
      if (bound_history < count && feedback(bound_history)) history = bound_history;
      const bool need_picture = bound_color >= count || known.output >= pass->output_count;
      const bool need_history = bound_history >= count;
      const bool need_motion = velocity.enabled && bound_motion >= count;
      const bool need_depth = z && depth_source.enabled && bound_depth >= count;
      if (layout.primary && (need_picture || need_history || need_motion || need_depth)) {
        // Different temporal stages can alternate in the same frame.
        // Cache only structural keys. Never evict the pending display proof.
        for (auto& entry : bindings_) {
          if (entry.layout == layout.primary || !entry.layout) {
            bindings = &entry;
            break;
          }
        }
        if (!bindings) {
          if (next_binding_ == selected_rules_) {
            next_binding_ = (next_binding_ + 1) % TemporalFrame::CAPACITY;
          }
          bindings = &bindings_[next_binding_];
          *bindings = {};
          next_binding_ = (next_binding_ + 1) % TemporalFrame::CAPACITY;
        }
      }
      if (bindings) {
        using enum database::Field;
        bindings->layout = layout.primary;
        if (need_picture) bindings->picture.Read(layout, "dx11.temporal", PASS, out.format, "picture");
        if (need_history && bindings->history.primary != layout.primary) {
          bindings->history.Read(layout, "dx11.temporal", HISTORY, out.format, "feedback");
        }
        if (need_motion) {
          bindings->motion.Read(layout, "dx11.temporal", MOTION, pass->inputs[role.motion].format, "velocity");
        }
        if (need_depth) {
          bindings->depth.Read(layout, "dx11.temporal", DEPTH, z->format, "depth");
        }
        const auto input = [&](uint32_t i) -> const Surface& { return pass->inputs[indices[i]]; };
        if (bound_color >= count && bindings->picture.output == out.slot) {
          hinted_picture = bindings->picture.Index(count, input);
        }
        if (need_history) {
          const auto prior = bindings->history.Index(count, input);
          if (prior < count && bindings->history.key.format == uint32_t(input(prior).format) && feedback(prior)) {
            history = prior;
          }
        }
      }
      if (need_history && history == count) {
        const auto hinted = edge(known.hint_history);
        if (hinted < count && feedback(hinted)) history = hinted;
      }
      if (need_history && history == count) {
        for (uint32_t i = 0; i < count; ++i) {
          if (!feedback(i)) continue;
          history = i;
          break;
        }
      }
      const auto judge = [&](const policy::EffectRead* inputs, uint32_t size) {
        return pass->compute
            ? policy::JudgeComputeEffect(inputs, size, writes.data(), pass->output_count, picture.width, picture.height)
            : policy::JudgePixelEffect(inputs, size, writes.data(), pass->output_count, picture.width, picture.height, traced);
      };
      policy::EffectVerdict verdict;
      bool direct_first = false;
      if (bound_color < count && history < count && vector < count && !reads[bound_color].vectors) {
        // Keep the complete edge for display, but evaluate only the known
        // input and its actual output. An unrelated MRT or a later color
        // write must not take the place of a confirmed shader register.
        const std::array bound{reads[bound_color], reads[history], reads[vector]};
        verdict = policy::JudgeComputeEffect(bound.data(), static_cast<uint32_t>(bound.size()), &writes[slot], 1,
                                             picture.width, picture.height);
        if (verdict.effect == policy::GameEffect::eTemporalAa) verdict.picture = static_cast<int>(bound_color);
      } else if (bindings && traced && !temporal_vectors && hinted_picture < count
          && bindings->picture.state == database::State::CONFIRMED && vector < count && history < count
          && reads[hinted_picture].drawn && !reads[hinted_picture].vectors) {
        if (pass->output_count == 1) {
          const std::array bound{reads[hinted_picture], reads[history], reads[vector]};
          verdict = judge(bound.data(), static_cast<uint32_t>(bound.size()));
          if (verdict.effect == policy::GameEffect::eTemporalAa) {
            verdict.picture = static_cast<int>(hinted_picture);
          }
        } else {
          // A screen and its history need only the direct judge. Keep all
          // reads so a later picture can still disprove the confirmed slot.
          direct_first = !pass->compute && policy::AsksDirect(verdict.effect, pass->output_count);
        }
      }
      if (!direct_first && verdict.effect != policy::GameEffect::eTemporalAa) {
        verdict = judge(reads.data(), count);
      }
      // Catalyst Clarity, docs/taa.md and renderer/dlss_pass.cpp: two HDR
      // pictures beside three R8 targets. There is no shader identity here.
      // The existing trace must first find RTV1, the previous history and
      // the independently rotating masks. Keep all five writes for replay.
      if (verdict.effect == policy::GameEffect::eNone && !pass->compute && frame.family == MotionFamily::eFrostbite
          && traced && slot == 1 && pass->output_count == 5 && pass->outputs[4].slot == 4
          && step.masks == ((1u << 0) | (1u << 3) | (1u << 4)) && history < count
          && pass->inputs[indices[history]].slot == 4 && picture.slot == 1 && picture.format == DXGI_FORMAT_R16G16_FLOAT
          && (!z || !z->slot) && (out.format == DXGI_FORMAT_R16G16B16A16_FLOAT || out.format == DXGI_FORMAT_R11G11B10_FLOAT)
          && reads[history].format == out.format && writes[2].format == out.format
          && writes[0].format == DXGI_FORMAT_R8_UNORM && writes[3].format == DXGI_FORMAT_R8_UNORM
          && writes[4].format == DXGI_FORMAT_R8_UNORM) {
        const auto hdr = policy::JudgeEffect(reads.data(), count, &writes[slot], 2, picture.width, picture.height);
        if (hdr.effect == policy::GameEffect::eTemporalAa && hdr.picture >= 0
            && pass->inputs[indices[hdr.picture]].slot == 3 && reads[hdr.picture].format == out.format) {
          verdict = hdr;
        }
      }
      bool screen = false;
      if (!pass->compute && traced && policy::AsksDirect(verdict.effect, pass->output_count)) {
        const auto direct = policy::JudgeDirectEffect(reads.data(), count, writes.data(), pass->output_count,
                                                       static_cast<int>(slot), picture.width, picture.height);
        if (direct.effect == policy::GameEffect::eTemporalAa) {
          screen = true;
          verdict = direct;
        } else if (direct_first) {
          // A companion mask can have its own feedback instead of a second picture.
          verdict = judge(reads.data(), count);
        }
      }
      if (verdict.effect == policy::GameEffect::eTemporalAa && verdict.picture >= 0) {
        const auto& threads = pass->shader.threads;
        const ::scene_feed::shader_threads::Group group{threads[0], threads[1], threads[2]};
        // Place only the displayed picture. Other targets (including a
        // same-size history) belong to the game's draw/dispatch.
        const auto outputs = policy::PlaceTaaOutputs(reads[verdict.picture], &writes[slot], &whole[slot],
                                                     1, pass->groups[0], pass->groups[1], group);
        role.color = indices[verdict.picture];
        role.layout = step.shape;
        role.depth_draws = depth ? depth->draws : 0;
        role.motion_draws = motion->draws;
        // Respawn's TSAA constants, read with the bound SRVs, supersede
        // the viewport which can change during the scene's geometry draws.
        const bool region = paired;
        role.width = region ? depth->width : picture.width;
        role.height = region ? depth->height : picture.height;
        role.part = role.width != picture.width || role.height != picture.height;
        role.cut = region && depth->cut;
        if (history < count) {
          role.history = indices[history];
          role.traced_history = true;
        }
        const bool scaled = temporal_vectors && !role.part && out.width < frame.width && out.height < frame.height;
        const bool partial = frame.family == MotionFamily::eCreation && !pass->compute && pass->output_count == 2
                             && viewport.TopLeftX == 0 && viewport.TopLeftY == 0
                             && viewport.Width < float(frame.width) && viewport.Height < float(frame.height)
                             && viewport.Width > 0 && viewport.Height > 0;
        // A direct output (or its whole copy) reaches the screen already.
        // Only an intermediate first MRT waits for a stretching draw.
        const bool corner = partial && !slot && out.id != displayed_ && !scene.last.outputs.Has(displayed_);
        if (partial && !paired) {
          const auto width = ::scene_feed::creation_policy::WholePart(viewport.Width);
          const auto height = ::scene_feed::creation_policy::WholePart(viewport.Height);
          const auto area = policy::RegionOf(0, 0, width, height, picture.width, picture.height, true);
          role.part = area.part;
          role.cut = width != viewport.Width && height != viewport.Height;
          role.width = area.width;
          role.height = area.height;
        }
        if ((outputs.dlss == 0 || screen) && (scaled || (out.width == frame.width && out.height == frame.height))
            && (!pass->compute || (pass->groups[2] == 1 && group.Valid()
                && policy::CoversImage(pass->groups[0], pass->groups[1], out.width, out.height, group)))) {
          role.temporal = true;
          role.output = slot;
          role.stretch = scaled ? Stretch::RESAMPLE : (corner ? Stretch::CORNER : Stretch::NONE);
          role.accepted = !accepted && !multiple && role.layout && history < count && !scene.trace.Incomplete()
                          && adjacent && scene.Motion() == motion->Key() && scene.last.displayedSlot == role.output && traced;
#if defined(NR_NEXUS_DEV_CONTROL)
          if (++summary.probes == 1 || role.accepted) {
            summary.pass = pass->index;
            summary.shader = pass->shader.crc32;
            summary.taa_srvs = pass->shader.taa_srvs;
            summary.globals_registers = pass->shader.globals_registers;
            summary.view_registers = pass->shader.view_registers;
            summary.compute = pass->compute;
            summary.history = !multiple && role.history != UINT32_MAX;
            summary.depth = depth && scene.Depth() == depth->id;
            summary.motion = adjacent && scene.Motion() == motion->Key();
            summary.layout = scene.Layout() == role.layout && scene.last.pipeline == step.pipeline
                             && scene.last.displayedSlot == role.output;
          }
#endif
          if (role.accepted) {
            accepted = true;
            proof = {.frame = pass->frame, .pass_index = pass->index, .shader_generation = step.pipeline,
                     .layout = role.layout, .color_id = pass->inputs[role.color].id,
                     .history_id = pass->inputs[role.history].id, .output_id = out.id};
            depth_ = paired ? depth->id : 0;
            motion_ = motion->Key();
            slot_ = role.output;
            if (!paired) {
              role.depth = UINT32_MAX;
            } else {
              role.reversed = depth->direction;
            }
            if (bindings) {
              selected_rules_ = static_cast<uint32_t>(bindings - bindings_.data());
              if (need_picture) bindings->picture.Select(pass->inputs[role.color].slot, out.slot);
              if (need_history) {
                const auto& prior = pass->inputs[role.history];
                bindings->history.Read(layout, "dx11.temporal", database::Field::HISTORY, prior.format, "feedback");
                bindings->history.Select(prior.slot);
              }
              if (need_motion) {
                bindings->motion.Select(pass->inputs[role.motion].slot);
#if defined(NR_NEXUS_DEV_CONTROL)
                // Report can promote or replace the recipe after this draw.
                proof.motion_rule = bindings->motion.Applied();
#endif
              }
              if (paired && need_depth) {
                bindings->depth.Select(z->slot);
#if defined(NR_NEXUS_DEV_CONTROL)
                proof.depth_rule = bindings->depth.Applied();
#endif
              }
            }
          }
        }
      }
    }
    if (remember) {
      Remember(*pass, step, at, signature, reads.data(), count, !multiple && depth ? depth->id : 0, motion->Key());
    }
    for (uint32_t i = 0; i < pass->output_count; ++i) {
      const auto& out = pass->outputs[i];
      if (out.id && !out.mip && Sized(out)) Written(out, 1, false, pass->viewport, 0, known.writes[i]);
    }
    if (role.accepted) stretch_ = role.stretch;
  }

  void ScaleDraw(ID3D11DeviceContext* context, Pass& pass, Resources& resources) noexcept {
    if (unity && unity->camera_event) {
      if (pass.compute) {
        for (uint32_t i = 0; i < pass.output_count; ++i) unity->Overwrite(pass.outputs[i].id);
      } else unity->Redirect(context, pass, resources, scene.trace);
    } else if (unity && unity->request.Scale() && !pass.compute) {
      unity->ScaleDraw(context, pass, resources, writes_[current_], scene.trace.Size(), depth_source, accepted);
    }
  }

  DisplayProof Finish(graph::Id displayed, ID3D11DeviceContext* context = nullptr,
                      DepthExport available = {}) noexcept {
    if (finished) return displayed == displayed_ ? proof : DisplayProof{};
    finished = true;
    displayed_ = displayed;
    // A quiet frame can retire the last GPU comparison of a probe burst.
    if (displayed && velocity.audit) proof.frame = frame;
    std::array<graph::Candidate, graph::kFrontier> pool{};
    std::array<policy::DepthUse, graph::kFrontier> depths;
    size_t depth_count = 0, local_depths = 0;
    uint64_t standalone = 0;
    candidates = 0;
    for (const auto& use : writes_[current_].table) {
      const bool attachment = use.live_depth || use.attachment.draws >= policy::kMinSceneDraws;
      const auto retained = use.kept_draws;
      if (!attachment && !retained && (!use.id || !use.draws || (!use.depth && !use.rank))) continue;
      if (!attachment && !use.depth && ::scene_feed::engine_motion::FromTemporalPass(frame.family)
          && !use.partner && !use.directed_motion) continue;
      if (candidates == pool.size()) {
        standalone = 0;
        scene.trace.Invalidate("candidate_capacity");
        break;
      }
      if (attachment) {
        depths[depth_count++] = use.attachment;
        if (!peer_order_ || use.order > peer_order_) {
          ++local_depths;
          if (use.live_depth && !use.with_color && use.attachment.width == frame.width && use.attachment.height == frame.height) {
            standalone = use.id;
          }
        }
      }
      pool[candidates++] = {use.id, use.Key(), !use.depth && !attachment,
                            std::max(retained, std::max(use.draws, use.attachment.draws)),
                            use.rank ? use.rank : use.kept_rank};
    }
    if (unity) {
      unity->Finish(scene.trace, displayed);
      if (unity->visible && unity->scale_pass) {
        proof.frame = frame;
        proof.scale_pass = unity->scale_pass;
      } else if (unity->visible && unity->saved) {
        proof.frame = frame;
        proof.unity_motion = unity->paired;
        proof.camera_event = unity->camera_event;
        const auto& color = unity->color.source;
        if (unity->scaled_layer) {
          proof.before_ui = unity->after_scale.image;
        } else if (unity->request.layer && !unity->turned && color.width == frame.width && color.height == frame.height) {
          proof.before_ui = unity->color.image;
        }
        if (proof.before_ui && (!unity->scaled_layer || unity->redirect_layout)) {
          // AfterEverything is a camera marker, not a PS. Only its
          // optional display-sized transfer has an actual shader layout.
          proof.layer_layout = database::Layout({unity->request.urp, unity->scaled_layer, color.slot,
                                                 uint32_t(color.format), uint32_t(unity->screen_family),
                                                 (unity->scaled_layer ? unity->redirect_layout : 0)});
        }
      }
    }
    // Geometry written directly to a different target is an observed
    // competing view only if the interval has no intervening image path.
    // Opaque post-processing may legitimately leave the selected depth
    // without a direct link even when other parts of the graph resolve.
    const auto selected = depth_source.Selected();
    const auto probing = probe_depth ? probe_depth->Selected() : 0;
    bool other_output = false, other_probe = false;
    const auto* shown = depth_source.enabled && (selected || probing) ? writes_[current_].Find(displayed) : nullptr;
    if (depth_source.enabled && (selected || probing) && displayed && (!shown || shown->id != displayed)
        && !scene.trace.Incomplete()) {
      bool image_path = false;
      for (size_t i = 0; i < scene.trace.Size(); ++i) {
        const auto& step = scene.trace.At(i);
        if (step.kind != graph::Kind::Geometry && step.kind != graph::Kind::Clear) {
          image_path = true;
          break;
        }
        if (!step.depth || (step.depth != selected && step.depth != probing)) continue;
        for (uint32_t w = 0; w < step.writes; ++w) {
          const auto color = step.write[w];
          if (color == step.depth || color == displayed) continue;
          other_output |= step.depth == selected;
          other_probe |= step.depth == probing;
        }
      }
      if (image_path) other_output = other_probe = false;
    }
    if (!FinishHistories(displayed, pool.data())) {
      scene.Finish(displayed, pool.data(), candidates, frame.sequence);
    }
    const auto& last = scene.last;
    proof.confirmed = accepted && displayed && !last.incomplete && last.temporal == 1
                      && last.pipeline == proof.shader_generation && last.shape == proof.layout
                      && last.displayedSlot == slot_ && last.outputs.Has(proof.output_id)
                      && (!depth_ || last.depth.Winner() == depth_)
                      && last.motion.Winner() == motion_ && last.passMotion == motion_;
    uint64_t bound_motion = last.directedMotion;
    bool direct_motion = bound_motion != 0, direct_depth = last.directedDepth != 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!proof.confirmed || direct_motion) proof.motion_rule = {};
    if (!proof.confirmed || direct_depth) proof.depth_rule = {};
    if (proof.motion_rule.layout) proof.motion_key = motion_;
    if (proof.depth_rule.layout) proof.depth_key = depth_;
    // A displayed motion pair uses the smaller key but the bound texture
    // can be the other member. Follow the same candidates the graph saw.
    if (direct_motion || direct_depth) {
      for (size_t i = 0; i < candidates; ++i) {
        const auto& item = pool[i];
        const auto id = item.motion ? last.directedMotion : last.directedDepth;
        if (!id || item.key != id) continue;
        const auto* use = writes_[current_].Find(item.resource);
        if (!use || use->id != item.resource || !use->directed.layout) continue;
        (item.motion ? proof.motion_key : proof.depth_key) = id;
        (item.motion ? proof.motion_rule : proof.depth_rule) = use->directed;
      }
    }
#endif
    if (proof.confirmed && selected_rules_ < bindings_.size()) {
      auto& source = bindings_[selected_rules_];
      source.picture.Report(database::Evidence::PROVEN);
      source.history.Report(database::Evidence::PROVEN);
      if (velocity.enabled && !direct_motion) {
        // Even a real UE velocity attachment can be entirely clear. Its
        // binding is located; only the image audit can promote that motion.
        const bool verified = measured_motion_key == motion_ && scene.feedback.Verified(true, frame.sequence) == motion_;
        source.motion.Report(verified ? database::Evidence::PROVEN : database::Evidence::LOCATED);
        if (source.motion.state != database::State::UNKNOWN && source.motion.slot == source.motion.observed) {
          bound_motion = motion_;
          direct_motion = source.motion.Direct(source.motion.observed);
        }
      }
      if (depth_ && depth_source.enabled && !direct_depth) {
        source.depth.Report(database::Evidence::PROVEN);
        direct_depth = source.depth.Direct(source.depth.observed);
      }
    }
    const auto hint = [&](const graph::Evidence& suggested) -> uint64_t {
      const auto key = suggested.Winner();
      return key && displayed && !last.incomplete && last.Linked(key) ? key : 0;
    };
    velocity.Finish(scene, pool.data(), candidates, frame.sequence, bound_motion, direct_motion, hint(hinted_motion));
    if (velocity.main && displayed) {
      proof.frame = frame;
      proof.motion = velocity.main;
      proof.other_motion = velocity.other;
    }
    if (depth_source.enabled && context) {
      // Prefer a directly related depth when the graph identifies one.
      // An absent graph edge does not invalidate the current depth pick.
      uint64_t visible = last.directedDepth;
      auto preferred = scene.Preferred(false, frame.sequence);
      if (!visible && displayed && !last.incomplete) {
        const bool compared = preferred && scene.feedback.Verified(false, frame.sequence) == preferred;
        const auto linked = compared || scene.DepthFits(preferred) ? preferred : last.depth.Winner();
        for (size_t i = 0; i < depth_count; ++i) {
          const auto key = depths[i].key;
          if (key == linked || (!linked && key == selected && scene.DepthFits(key))) visible = key;
        }
        // Only break an unresolved tie among captured leaders. Keep a
        // viable main channel live when the hint is the comparison image.
        const auto suggested = hint(hinted_depth);
        if (!linked && suggested && (suggested == selected || suggested == probing) && scene.DepthFits(suggested)) {
          preferred = suggested;
          if (!visible) visible = suggested;
        }
      }
      // Color can be uploaded independently. A single full-size depth
      // pass without any color binding has no edge into the color graph.
      if (!displayed || local_depths != 1 || last.HasLinks(false)) standalone = 0;
      proof.independent_depth = depth_source.Finish(context, depths.data(), depth_count, visible,
                                                    standalone, available,
                                                    preferred,
                                                    other_output && !last.visited && !last.incomplete,
                                                    last.directedDepth != 0);
      // CloseStats, Capture and Discovery::Alternative. A burst compares
      // one other linked plane, with its own direction, on this same frame.
      // A camera with a rotating set of DSVs must not compete with itself.
      const auto main = proof.independent_depth ? proof.independent_depth : depth_source.Expected();
      if (!direct_depth || main != (last.directedDepth ? last.directedDepth : depth_)) {
        next_depth = scene.Alternative(pool.data(), candidates, false, main, frame.sequence);
      }
      if (probe_depth) {
        const auto probe = probe_depth->Selected();
        const auto candidate = (last.directedDepth ? last.directedDepth
                                : probe && displayed && (!last.HasLinks(false) || last.Linked(probe)) ? probe : 0);
        const auto saved = probe_depth->Finish(context, depths.data(), depth_count, candidate, 0,
                                               last.directedDepth ? available : DepthExport{}, 0,
                                               other_probe && !last.visited && !last.incomplete,
                                               last.directedDepth != 0);
        if (!proof.independent_depth && saved && (!available.texture || saved == visible)
            && (!visible || saved == visible)) proof.independent_depth = saved;
        else if (saved != proof.independent_depth) proof.other_depth = saved;
        // Use::Key widens a surface ID to the graph's 64-bit candidate key.
        if (const auto* packed = writes_[current_].Find(static_cast<graph::Id>(last.directedDepth));
            packed && saved && saved == last.directedDepth
            && probe_depth->image.encoding != DepthEncoding::DEVICE) {
          // Retain the geometry camera on its own DSV. The second
          // channel owns the packed plane, not a competing depth probe.
          depth_source.Expect(packed->camera_depth ? packed->camera_depth : selected);
          next_depth = probe;
        }
      }
      depth_visible = proof.independent_depth || depth_source.following || available.texture;
      if (proof.independent_depth) {
        proof.frame = frame;
        const auto& image = SelectedDepth().image;
        proof.scene_width = image.active.width;
        proof.scene_height = image.active.height;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (summary.probes) {
      summary.accepted = accepted;
      summary.confirmed = proof.confirmed;
      summary.steps = scene.lastSteps;
      summary.candidates = candidates;
      summary.visited = last.visited;
      summary.temporal = last.temporal;
      summary.others = last.others;
      summary.partial = last.partial;
      summary.leading_depths = last.leadingCount;
      summary.motion_tied = last.motion.tied;
      summary.incomplete = last.incomplete;
      summary.reason = scene.lastWhy;
      summary.displayed_slot = last.displayedSlot;
      summary.pipeline = last.pipeline;
    }
#endif
    return proof;
  }

 private:
  struct TemporalBindings {
    uint64_t layout = 0;
    BindingRule picture, history, motion, depth;
  };
  std::array<TemporalBindings, TemporalFrame::CAPACITY> bindings_{};
  uint32_t selected_rules_ = UINT32_MAX, next_binding_ = 0;
  std::array<Writes, 2> writes_{};
  std::array<TemporalFrame, 2> temporal_{};
  graph::Trace filtered_;
  uint32_t current_ = 0, order_ = 0, peer_order_ = 0;
  graph::Id displayed_ = 0;
  uint64_t depth_ = 0, motion_ = 0;
  uint32_t slot_ = UINT32_MAX;
  Stretch stretch_ = Stretch::NONE;

  void Remember(const Pass& pass, const graph::Step& step, size_t at, uint64_t signature, const policy::EffectRead* reads,
                uint32_t count, uint64_t depth, uint64_t motion) noexcept {
    auto& current = temporal_[current_];
    if (current.count == current.passes.size()) {
      current.overflow = true;
      return;
    }
    const uint32_t index = current.count++;
    const auto& out = pass.outputs[pass.graph.temporal ? pass.graph.output : 0];
    auto& item = current.passes[index];
    item = {.step = at, .pipeline = step.pipeline, .signature = signature, .depth = depth, .motion = motion,
            .pass = pass.index, .width = out.width, .height = out.height, .format = out.format,
            .qualified = pass.graph.temporal};
#if defined(NR_NEXUS_DEV_CONTROL)
    summary.recorded = current.count;
    auto& diagnostic = summary.temporal_candidates[index];
    diagnostic.pass = pass.index;
    diagnostic.shader = pass.shader.crc32;
    diagnostic.compute = pass.compute;
    diagnostic.qualified = item.qualified;
    diagnostic.width = out.width;
    diagnostic.height = out.height;
    diagnostic.format = out.format;
    diagnostic.outputs = pass.output_count;
    for (uint32_t i = 0; i < count; ++i) {
      if (reads[i].vectors || !policy::PictureFormat(reads[i].format)) continue;
      diagnostic.pictures += reads[i].drawn;
      diagnostic.histories += reads[i].drawnBefore;
    }
#endif
    const auto& previous = temporal_[current_ ^ 1];
    if (!depth || previous.overflow || index >= previous.count) return;
    const auto& prior = previous.passes[index];
    // The relative order of the temporal stages matters. The number of
    // intervening unrelated draws and the ping-pong allocation do not.
    if (prior.pipeline != item.pipeline || prior.signature != signature || prior.depth != depth
        || prior.motion != motion || prior.qualified != item.qualified) return;
    for (uint32_t i = 0; i < previous.count; ++i) {
      const auto& writer = previous.passes[i];
      if (!writer.outputs.Feeds(step)) continue;
      // A second history of unknown provenance can be this effect's own.
      // Require every historical picture to come from the same writer.
      if (item.owner != UINT32_MAX) {
        item.owner = UINT32_MAX;
        return;
      }
      for (uint32_t r = 0; r < count; ++r) {
        if (!(step.historical & (1u << r))) continue;
        const auto& image = reads[r];
        if (!writer.outputs.Has(image.id) || image.width != writer.width || image.height != writer.height
            || image.format != writer.format) return;
      }
      item.owner = i;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (item.owner != UINT32_MAX) {
      diagnostic.previous_pass = previous.passes[item.owner].pass;
      diagnostic.self = item.owner == index;
      diagnostic.stable = item.owner == prior.owner;
    }
#endif
  }

  bool FinishHistories(graph::Id displayed, const graph::Candidate* pool) noexcept {
    auto& current = temporal_[current_];
    if (!displayed || scene.trace.Incomplete() || current.overflow) {
      current.count = 0;
      return false;
    }
    const auto& previous = temporal_[current_ ^ 1];
    bool stable = current.count > 1 && current.count == previous.count;
    const uint32_t owner = current.count ? current.passes[0].owner : UINT32_MAX;
    for (uint32_t i = 0; i < current.count; ++i) {
      auto& item = current.passes[i];
      const auto& source = scene.trace.At(item.step);
      stable = stable && item.depth && item.depth == current.passes[0].depth && item.motion == current.passes[0].motion
               && item.owner == owner && previous.passes[i].owner == owner;
      if (source.writes != 1 || source.preserves) continue;
      // Reuse the upstream tracking of exact copies, resolves and later
      // overwrites. Never guess the writer of a truncated list of aliases.
      item.outputs.Follow(source, true);
      for (size_t j = item.step + 1; item.outputs.count && j < scene.trace.Size(); ++j) {
        const auto& next = scene.trace.At(j);
        if (next.preserves) {
          // A blend retains a contribution, not an exact history image.
          for (uint32_t w = 0; w < next.writes; ++w) {
            if (item.outputs.Has(next.write[w])) item.outputs = {};
          }
          continue;
        }
        item.outputs.Follow(next, false);
        if (item.outputs.count == graph::kReads) {
          item.outputs = {};
          break;
        }
      }
    }
    if (!stable || owner >= current.count || !current.passes[owner].qualified) return false;
    const auto& producer = current.passes[owner];
    for (uint32_t i = 0; i < current.count; ++i) {
      if (i != owner && current.passes[i].pipeline == producer.pipeline) return false;
    }
    // Trace exposes immutable steps. Reclassify only the proven borrowers,
    // retaining their dependencies and all upstream rejection checks.
    filtered_.Reset();
    uint32_t index = 0;
    for (size_t i = 0; i < scene.trace.Size(); ++i) {
      const auto& step = scene.trace.At(i);
      const bool tracked = index < current.count && current.passes[index].step == i;
      if (tracked && index != owner) {
        auto borrowed = step;
        borrowed.other = true;
        filtered_.Record(borrowed);
      } else {
        filtered_.Record(step);
      }
      if (tracked) ++index;
    }
    const auto result = filtered_.Resolve(displayed, pool, candidates, scene.feedback, frame.sequence);
    const auto& source = scene.trace.At(producer.step);
    if (result.incomplete || result.temporal != 1 || result.pipeline != producer.pipeline || result.shape != source.shape
        || result.displayedSlot != 0 || result.passMotion != producer.motion || result.depth.Winner() != producer.depth
        || !result.outputs.Has(source.write[0])) return false;
    std::swap(scene.trace, filtered_);
    scene.Finish(displayed, result);
#if defined(NR_NEXUS_DEV_CONTROL)
    for (uint32_t i = 0; i < current.count; ++i) summary.temporal_candidates[i].other = i != owner;
#endif
    return true;
  }

  bool Sized(const Surface& target) const noexcept {
    return !target.mip && policy::SceneSized(target.width, target.height, frame.width, frame.height);
  }

  void Written(const Surface& target, uint32_t draws, bool depth, const D3D11_VIEWPORT& viewport,
               graph::Id camera_depth = 0, ProgramWrite produced = {}) noexcept {
    if (target.id == proof.output_id) stretch_ = Stretch::NONE;
    auto* use = writes_[current_].Find(target.id);
    if (!use) return scene.trace.Invalidate("write_capacity");
    use->id = target.id;
    use->order = ++order_;
    use->draws += draws;
    // An MSAA color attachment can connect a resolve to its depth, even
    // though the velocity decoder reads single-sample fields.
    use->rank = depth || target.samples > 1
        || ::scene_feed::engine_motion::NeverVelocity(frame.family, target.format)
        ? 0 : policy::VelocityRank(target.format);
    use->partner = 0;
    use->camera_depth = camera_depth;
    use->produced = produced;
#if defined(NR_NEXUS_DEV_CONTROL)
    use->directed = {};
#endif
    use->directed_motion = false;
    use->depth = depth;
    if (!depth) {
      if (use->rank) velocity.Draw(target, draws, viewport);
      return;
    }
    const bool creation = frame.family == MotionFamily::eCreation;
    const auto width = creation ? ::scene_feed::creation_policy::WholePart(viewport.Width) : viewport.Width;
    const auto height = creation ? ::scene_feed::creation_policy::WholePart(viewport.Height) : viewport.Height;
    use->cut = width != viewport.Width && height != viewport.Height;
    const auto region = policy::RegionOf(viewport.TopLeftX, viewport.TopLeftY, width, height,
                                         target.width, target.height, true);
    if (std::abs(viewport.TopLeftX - region.x) > .5f || std::abs(viewport.TopLeftY - region.y) > .5f
        || std::abs(width - region.width) > .5f || std::abs(height - region.height) > .5f
        || (use->width && (use->width != region.width || use->height != region.height
                          || use->x != region.x || use->y != region.y))) {
      use->conflicting = true;
    }
    use->x = region.x;
    use->y = region.y;
    use->width = region.width;
    use->height = region.height;
  }
};

struct Window {
  static constexpr uint32_t TARGETS = 1, VIEWPORT = 2, DEPTH_STATE = 4, ALL = TARGETS | VIEWPORT | DEPTH_STATE;
  std::atomic_bool watch_depth{false}, watch_motion{false}, watch_ui{false};
  bool Watching() const noexcept {
    return watch_depth.load(std::memory_order_relaxed) || watch_motion.load(std::memory_order_relaxed);
  }
  std::atomic_uint64_t camera_device{0};
  bool depth_requested = false, delivered_depth = false, motion_requested = false;
  std::atomic<ID3D11DeviceContext*> resume_depth{nullptr};
  std::mutex mutex;
  std::unique_ptr<Tracker> tracker;
  std::atomic<ID3D11DeviceContext*> active{nullptr};
  std::atomic_uint32_t dirty{ALL};
  Geometry bindings;
  ViewReader reader;
  uint32_t draws = 0, misses = 0, pause = 0, stable = 0;
  uint64_t windows = 0, matches = 0, probes = 0;
  uint64_t finishes = 0, confirmed = 0;
  uint64_t target_queries = 0, viewport_queries = 0;
  bool need_viewport = true;
#if defined(NR_NEXUS_DEV_CONTROL)
  CommandCounts commands;
  ProbeSummary last_probe;
#endif

  void Flush() noexcept {
    if (!draws) return;
    tracker->Draw(bindings, draws);
    draws = 0;
  }

  DisplayProof Finish(ID3D11Texture2D* displayed, DepthExport available = {}) noexcept {
    const auto id = internal::SurfaceId(displayed);
    if (tracker->finished) return tracker->Finish(id);
    const auto context = active.exchange(nullptr, std::memory_order_acq_rel);
    watch_depth.store(false, std::memory_order_relaxed);
    watch_motion.store(false, std::memory_order_relaxed);
    watch_ui.store(false, std::memory_order_relaxed);
    camera_device.store(0, std::memory_order_release);
    Flush();
    const auto proof = tracker->Finish(id, context, available);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (tracker->summary.probes) last_probe = tracker->summary;
#endif
    ++finishes;
    if (proof.confirmed) ++confirmed;
    return proof;
  }

  void Stop() noexcept {
    active.store(nullptr, std::memory_order_release);
    watch_depth.store(false, std::memory_order_relaxed);
    watch_motion.store(false, std::memory_order_relaxed);
    watch_ui.store(false, std::memory_order_relaxed);
    camera_device.store(0, std::memory_order_release);
    resume_depth.store(nullptr, std::memory_order_release);
    delivered_depth = false;
    tracker.reset();
    draws = misses = stable = 0;
    reader.reuse = false;
  }
};
inline Window window;

inline void Reset() noexcept {
  std::lock_guard lock(window.mutex);
  window.Stop();
  window.pause = 0;
}

inline void PeerPresent(ID3D11DeviceContext* context) noexcept {
  if (window.active.load(std::memory_order_acquire) != context) return;
  std::lock_guard lock(window.mutex);
  if (window.active.load(std::memory_order_relaxed) != context || !window.tracker) return;
  window.Flush();
  window.tracker->PeerPresent();
}

// Caller holds window.mutex.
inline bool Start(ID3D11DeviceContext* context, Frame next, bool* reuse, bool need_depth, uint64_t camera_device) noexcept {
  window.resume_depth.store(nullptr, std::memory_order_release);
  window.pause = 0;
  if (!window.tracker) {
    window.tracker.reset(new (std::nothrow) Tracker{});
    if (!window.tracker) return false;
  }
  window.tracker->Begin(next, need_depth, camera_device != 0, window.motion_requested);
  if (window.tracker->depth_source.vertex) window.camera_device.store(camera_device, std::memory_order_release);
  window.watch_depth.store(need_depth, std::memory_order_relaxed);
  window.watch_motion.store(window.motion_requested, std::memory_order_relaxed);
  ++window.windows;
  // Continue tracing every displayed image, including the shader, binding
  // identities and history. Periodically re-read even immutable descriptions.
  *reuse = window.reader.reuse = window.stable % 64 != 0;
  window.dirty.store(Window::ALL, std::memory_order_relaxed);
  window.active.store(context, std::memory_order_release);
  return true;
}

// Only the consumer knows whether the native route actually provided fields.
// Unsupported scenes pay for short contiguous runs with a bounded retry.
inline bool Advance(ID3D11DeviceContext* context, Frame next, ID3D11Texture2D* displayed,
                    bool requested, bool continuous, bool* reuse, bool need_depth = false, uint64_t camera_device = 0,
                    UnityRequest unity = {}, bool need_motion = false) noexcept {
  std::lock_guard lock(window.mutex);
  *reuse = false;
  if (!requested || !displayed || !continuous || !next.epoch) {
    window.Stop();
    window.pause = 0;
    if (!requested || !displayed || !next.epoch) return false;
  }
  // A depth request can arrive while the motion search is cooling down.
  // Count only completed intervals that actually had this reader.
  const bool start_depth = need_depth && !window.depth_requested;
  const bool start_motion = need_motion && !window.motion_requested;
  window.depth_requested = need_depth;
  window.motion_requested = need_motion;
  if (!need_depth) {
    window.resume_depth.store(nullptr, std::memory_order_release);
    window.delivered_depth = false;
  }
  if (start_depth || start_motion || unity.owner) window.pause = 0;
  if (window.pause) {
    --window.pause;
    return false;
  }
  if (window.tracker) {
    if (!window.tracker->finished) window.Finish(displayed);
    if (need_depth && window.tracker->proof.independent_depth) window.delivered_depth = true;
    if (start_depth || unity.owner) {
      window.misses = 0;
    } else if ((window.tracker->proof.confirmed && window.tracker->scene.Layout())
               || window.tracker->depth_visible || window.tracker->proof.motion) {
      window.misses = 0;
      ++window.stable;
    } else {
      window.stable = 0;
      if (++window.misses >= 8) {
        const bool resume = window.delivered_depth;
        window.Stop();
        if (resume) {
          window.delivered_depth = true;
          window.resume_depth.store(context, std::memory_order_release);
        }
        window.pause = 55;
        return false;
      }
    }
  }
  if (!Start(context, next, reuse, need_depth, camera_device)) return false;
  auto& source = window.tracker->unity;
  if (source && unity.owner != source->request.owner) source.reset();
  if (unity.owner && !source) source.reset(new (std::nothrow) UnitySceneSource{});
  if (source) {
    D3D11_TEXTURE2D_DESC display{};
    if (unity.scene_sr) displayed->GetDesc(&display);
    source->Begin(unity, unity.Scale() ? internal::SurfaceId(displayed) : 0, display.Format);
  }
  return true;
}

inline void Record(ID3D11DeviceContext* context, Pass* pass, const ViewReader& reader,
                   const ProgramRoles& roles, Resources* resources) noexcept {
  std::lock_guard lock(window.mutex);
  if (window.active.load(std::memory_order_acquire) != context || !window.tracker
      || window.tracker->frame.sequence != pass->frame.sequence || window.tracker->frame.epoch != pass->frame.epoch) return;
  window.Flush();
  window.reader.hits += reader.hits;
  bool preserves = false;
  if (!pass->compute) {
    const auto& viewport = pass->viewport;
    const auto& selected = window.tracker->scene.last;
    const auto slot = (roles.output < pass->output_count ? roles.output
                       : selected.pipeline == pass->shader.generation && selected.displayedSlot < pass->output_count
                           ? selected.displayedSlot : 0u);
    const auto& target = pass->outputs[slot];
    // Creation can write its scene into a corner, keeping the other
    // target for history. This draw still runs and writes both targets.
    const bool corner = pass->frame.family == MotionFamily::eCreation && pass->output_count == 2
                        && target.width == pass->frame.width && target.height == pass->frame.height
                        && viewport.Width < float(target.width) && viewport.Height < float(target.height);
    preserves = viewport.TopLeftX != 0 || viewport.TopLeftY != 0
                || (!corner && (viewport.Width != static_cast<float>(target.width)
                                || viewport.Height != static_cast<float>(target.height)));
    ComPtr<ID3D11BlendState> blend;
    context->OMGetBlendState(&blend, nullptr, nullptr);
    if (blend) {
      D3D11_BLEND_DESC desc{};
      blend->GetDesc(&desc);
      const auto& active = desc.RenderTarget[desc.IndependentBlendEnable ? target.slot : 0];
      preserves |= active.BlendEnable || (active.RenderTargetWriteMask & 7u) != 7u;
    }
    // A clipped UI quad can still have a full-screen viewport. It
    // preserves the camera already delivered in place outside its clip.
    const auto& source = window.tracker->unity;
    if (!preserves && source && source->camera_event && source->output == target.id) {
      ComPtr<ID3D11RasterizerState> raster;
      context->RSGetState(&raster);
      D3D11_RASTERIZER_DESC state{};
      if (raster) raster->GetDesc(&state);
      if (state.ScissorEnable) {
        D3D11_RECT rect{};
        UINT count = 1;
        context->RSGetScissorRects(&count, &rect);
        preserves = !count || (count == 1 && (rect.left > 0 || rect.top > 0
            || rect.right < LONG(target.width) || rect.bottom < LONG(target.height)));
      }
    }
  }
  auto& vectors = window.tracker->velocity;
  const auto& unity = window.tracker->unity;
  const bool track_unity = unity && (unity->request.Scale() || unity->request.scene_sr);
  if (vectors.enabled && track_unity && resources) {
    for (uint32_t i = 0; i < pass->output_count; ++i) vectors.Bind(pass->outputs[i], resources->outputs[i]);
  }
  window.tracker->Record(pass, preserves, &reader, &roles, resources);
  if (resources && track_unity) window.tracker->ScaleDraw(context, *pass, *resources);
  if (pass->graph.temporal) ++window.probes;
  if (pass->graph.accepted) ++window.matches;
}

inline ID3D11DeviceContext* Current(reshade::api::command_list* list) noexcept {
  auto* context = window.active.load(std::memory_order_acquire);
  return context && list && scene_feed::Enabled() && reinterpret_cast<uintptr_t>(context) == list->get_native()
      ? context : nullptr;
}

using VelocityBindings = std::array<ComPtr<ID3D11Texture2D>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT>;

inline void ReadTargets(ID3D11DeviceContext* context, ViewReader& reader, const Frame& frame,
                        Geometry& binding, ComPtr<ID3D11Texture2D>* texture, UnitySceneSource* unity = nullptr,
                        MotionCandidates* vectors = nullptr, VelocityBindings* recorded = nullptr) noexcept {
  binding.colors = {};
  binding.depth = {};
  binding.color_bound = false;
  ID3D11RenderTargetView* colors[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
  ComPtr<ID3D11DepthStencilView> depth;
  context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, colors, &depth);
  for (uint32_t i = 0; i < binding.colors.size(); ++i) {
    ComPtr<ID3D11RenderTargetView> view;
    view.Attach(colors[i]);
    if (!view) continue;
    binding.color_bound = true;
    ComPtr<ID3D11Texture2D> written;
    const bool camera = unity && !unity->seen;
    if (!reader.Read<D3D11_RENDER_TARGET_VIEW_DESC>(view.Get(), D3D11_RTV_DIMENSION_TEXTURE2D, frame, i,
          &binding.colors[i], camera ? std::addressof(written) : nullptr)) continue;
    if (camera && written) unity->Target(binding.colors[i], written);
    else if (unity) unity->Bound(binding.colors[i]);
    if ((recorded || (vectors && vectors->enabled)) && binding.colors[i].samples == 1
        && policy::VelocityRank(binding.colors[i].format)) {
      if (!written) {
        ComPtr<ID3D11Resource> resource;
        view->GetResource(&resource);
        if (resource) resource.As(&written);
      }
      if (recorded) (*recorded)[i] = std::move(written);
      else vectors->Bind(binding.colors[i], written);
    }
  }
  if (depth && !reader.Read<D3D11_DEPTH_STENCIL_VIEW_DESC>(depth.Get(), D3D11_DSV_DIMENSION_TEXTURE2D,
                                                          frame, 0, &binding.depth, texture)) {
    if (texture) texture->Reset();
  }
}

// Geometry does not need per-draw state queries. Read the actual targets once
// after a binding change and coalesce the draws until the next graph edge.
inline bool GeometryDraw(ID3D11DeviceContext* context, bool depth_only = false,
                         Draw draw = {}, UINT instances = 1) noexcept {
  if (!context || context != window.active.load(std::memory_order_acquire)) return false;
  std::lock_guard lock(window.mutex);
  if (!window.tracker || context != window.active.load(std::memory_order_relaxed)) return false;
  const auto dirty = window.dirty.exchange(0, std::memory_order_relaxed);
  if (dirty) {
    window.Flush();
    auto& binding = window.bindings;
    if (dirty & Window::VIEWPORT) window.need_viewport = true;
    if (dirty & Window::TARGETS) {
      auto& source = window.tracker->depth_source;
      ComPtr<ID3D11Texture2D> texture;
      auto& probe = window.tracker->probe_depth;
      const bool bind = source.NeedsResource() || (probe && probe->NeedsResource());
      ReadTargets(context, window.reader, window.tracker->frame, binding, bind ? std::addressof(texture) : nullptr,
                  window.tracker->unity.get(), &window.tracker->velocity);
      ++window.target_queries;
      if (texture) window.tracker->BindDepth(binding.depth, texture);
    }
    if (dirty & (Window::TARGETS | Window::DEPTH_STATE)) {
      binding.depth_writable = false;
      binding.depth_reversed = binding.depth.id && window.tracker->depth_source.enabled
                                   ? DepthWriteDirection(context, binding.depth_writable) : std::nullopt;
    }
    if ((binding.depth.id || window.tracker->velocity.enabled) && window.need_viewport) {
      UINT count = 1;
      context->RSGetViewports(&count, &binding.viewport);
      ++window.viewport_queries;
      window.need_viewport = false;
      if (count != 1) binding.viewport = {};
    }
  }
  if (auto* source = window.tracker->unity.get(); source && (source->overlay.clean || source->screen_output)) {
    for (const auto& target : window.bindings.colors) {
      const bool screen = target.id && target.id == source->screen_output;
      if (!screen && (target.id != source->output || !source->overlay.clean)) continue;
      auto& image = screen ? source->screen_ui : source->overlay;
      if (!target.slot && image.Mirror(context, target, draw, instances)) {
        // Even a three-index UI element is an overlay here. Leave its
        // original draw to the game, with the original state restored.
        ++window.draws;
        return true;
      }
      source->Overwrite(target.id);
      break;
    }
  }
  if (window.bindings.depth_writable) {
    window.tracker->depth_source.CameraDraw(context, window.bindings.depth);
    if (auto& probe = window.tracker->probe_depth) probe->CameraDraw(context, window.bindings.depth);
  }
  if (!depth_only) {
    ++window.draws;
  } else if (window.bindings.depth_writable) {
    // The pixel pass records its own color edges, if any.
    window.Flush();
    const auto& binding = window.bindings;
    window.tracker->Draw({.depth = binding.depth, .viewport = binding.viewport,
                           .depth_reversed = binding.depth_reversed, .color_bound = binding.color_bound,
                           .depth_writable = true}, 1);
  }
  return false;
}

namespace api = reshade::api;

// Adapted from MFG Unlocker v1.8.2 live_d3d11.cpp, Recorder, ListNotes,
// ListExecuting and EndDepthSegment. Copyright (c) 2026 Michael Robles.
// The recording thread alone writes these notes. A finished command list
// owns its immutable notes and can execute again in another base frame.
struct __declspec(uuid("81f773f2-3041-445b-9143-133f78644aa4")) DepthList {
  // The same snapshot may be retained through an enclosing command
  // list after the original list has been released. Charge it once.
  struct Reservation {
    uint64_t bytes = 0;
    ~Reservation() {
      if (bytes) allocated.fetch_sub(bytes, std::memory_order_relaxed);
    }
  };
  struct Note {
    Geometry targets;
    VelocityBindings velocity;
    // Original DSV for a draw, private D or M snapshot for an overwrite.
    std::shared_ptr<Reservation> charge;
    ComPtr<ID3D11Texture2D> texture;
    uint32_t draws = 0;
    std::optional<float> clear;
    bool drawn_here = false;
    graph::Id source = 0;
    graph::Kind kind = graph::Kind::Clear;
  };
  std::vector<Note> notes;
  // The recording context cannot consult a future ExecuteCommandList.
  // Follow the selected images while recording, as in Recorder::Save.
  bool vectors = false;
  struct Selection {
    uint64_t key = 0;
    Surface surface;
    ID3D11Texture2D* texture = nullptr;  // Owned by the drawing note.
  };
  std::array<Selection, 2> selection{};

  void Written(const Note& note) noexcept {
    for (size_t i = 0; i < note.velocity.size(); ++i) {
      if (!note.velocity[i]) continue;
      const auto& surface = note.targets.colors[i];
      for (auto& item : selection) {
        if (surface.id == item.key) item = {surface.id, surface, note.velocity[i].Get()};
      }
    }
  }

  Frame frame;
  uint64_t generation = 0;
  bool dirty = true, closed = false, closing = false, incomplete = false;
  static inline std::atomic_uint64_t allocated{0};
  static inline std::atomic_uint32_t live{0};

  DepthList() { live.fetch_add(1, std::memory_order_relaxed); }
  DepthList(const DepthList&) = delete;
  DepthList& operator=(const DepthList&) = delete;
  ~DepthList() {
    Reset();
    live.fetch_sub(1, std::memory_order_relaxed);
  }

  void Reset() noexcept {
    notes.clear();
    vectors = false;
    selection = {};
    generation = 0;
    dirty = true;
    closing = incomplete = false;
  }

  Note* Append() noexcept {
    if (!incomplete && notes.size() < 65536) {
      try {
        return &notes.emplace_back();
      } catch (const std::bad_alloc&) {
      }
    }
    incomplete = true;
    return nullptr;
  }

  void Draw(ID3D11DeviceContext* context) noexcept {
    if (!dirty) {
      ++notes.back().draws;
      return;
    }
    auto* note = Append();
    if (!note) return;
    dirty = false;
    note->draws = 1;
    ViewReader reader{.reuse = true};
    auto& binding = note->targets;
    ReadTargets(context, reader, frame, binding, std::addressof(note->texture), nullptr, nullptr,
                vectors ? std::addressof(note->velocity) : nullptr);
    if (vectors) Written(*note);
    if (!binding.depth.id && !vectors) return;
    if (binding.depth.id) binding.depth_reversed = DepthWriteDirection(context, binding.depth_writable);
    UINT count = 1;
    context->RSGetViewports(&count, &binding.viewport);
    if (count != 1) binding.viewport = {};
  }

  void Clear(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, const float* clear) noexcept {
    ViewReader reader{.reuse = true};
    Surface target;
    if (!reader.Read<D3D11_DEPTH_STENCIL_VIEW_DESC>(view, D3D11_DSV_DIMENSION_TEXTURE2D, frame, 0, &target)
        || !policy::SceneSized(target.width, target.height, frame.width, frame.height)) return;
    dirty = true;
    auto* note = Append();
    if (!note) return;
    note->targets.depth = target;
    if (!clear) return;
    note->clear = *clear;
    Save(context, *note);
  }

  void Transfer(ID3D11DeviceContext* context, graph::Id dst, graph::Id src, graph::Kind kind) noexcept {
    dirty = true;
    auto* note = Append();
    if (!note) return;
    note->targets.depth.id = dst;
    note->source = src;
    note->kind = kind;
    if (vectors) Save(context, *note);
  }

  void Save(ID3D11DeviceContext* context, Note& note) noexcept {
    auto& target = note.targets.depth;
    ID3D11Texture2D* texture = nullptr;
    if (note.clear) {
      for (size_t i = notes.size() - 1; i; --i) {
        const auto& prior = notes[i - 1];
        if (prior.targets.depth.id != target.id) continue;
        if (!prior.draws) return;
        if (!prior.targets.depth_writable) continue;
        texture = prior.texture.Get();
        break;
      }
    } else {
      for (auto& item : selection) {
        if (!item.texture || item.key != target.id) continue;
        target = item.surface;
        texture = std::exchange(item.texture, nullptr);
        break;
      }
    }
    if (!texture) return;
    note.drawn_here = true;

    // Before ExecuteCommandList the target does not contain this draw.
    // After it, the clear has already destroyed it. Save in the list.
    const auto copy = note.clear ? DepthCopyDesc(texture, target)
        : D3D11_TEXTURE2D_DESC{.Width = target.width, .Height = target.height, .MipLevels = 1, .ArraySize = 1,
                               .Format = target.format, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    const uint64_t charge = uint64_t(copy.Width) * copy.Height * 8 * copy.SampleDesc.Count;
    constexpr uint64_t LIMIT = 256ull * 1024 * 1024;  // MFG Unlocker kListBytes
    if (copy.Format == DXGI_FORMAT_UNKNOWN || charge > LIMIT) return;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    try {
      note.charge = std::make_shared<Reservation>();
    } catch (const std::bad_alloc&) {
      return;
    }
    note.charge->bytes = charge;
    if (allocated.fetch_add(charge, std::memory_order_relaxed) > LIMIT - charge
        || FAILED(device->CreateTexture2D(&copy, nullptr, &note.texture))) {
      note.charge.reset();
      return;
    }
    CopyWhole(context, note.texture.Get(), texture, target.subresource);
  }

  // Recorder::Executing / Executed. Bindings are explicit in each draw
  // group, so replay can flatten the notes without querying child state.
  void Executing(ID3D11DeviceContext* context, const DepthList& child) noexcept {
    dirty = true;
    if (child.incomplete || child.generation != generation) {
      incomplete = true;
      return;
    }
    for (const auto& inner : child.notes) {
      auto* note = Append();
      if (!note) return;
      *note = inner;
      // The child can start by clearing an image drawn by the parent.
      // Record that save here, immediately before the child executes.
      if (note->draws && vectors) Written(*note);
      if (note->draws) continue;
      if (!note->drawn_here) {
        if (note->clear || vectors) Save(context, *note);
      } else if (vectors) {
        for (auto& item : selection) {
          if (item.key == note->targets.depth.id) item.texture = nullptr;
        }
      }
    }
  }

  void Dispatch(ID3D11DeviceContext* context) noexcept {
    // A compute write can replace a color attachment before display.
    // Invalidate only the images actually bound as outputs of this dispatch.
    ID3D11UnorderedAccessView* outputs[D3D11_PS_CS_UAV_REGISTER_COUNT]{};
    context->CSGetUnorderedAccessViews(0, D3D11_PS_CS_UAV_REGISTER_COUNT, outputs);
    ViewReader reader{.reuse = true};
    for (UINT i = 0; i < D3D11_PS_CS_UAV_REGISTER_COUNT; ++i) {
      ComPtr<ID3D11UnorderedAccessView> view;
      view.Attach(outputs[i]);
      Surface output;
      ComPtr<ID3D11Texture2D> texture;
      if (!view || !reader.Read<D3D11_UNORDERED_ACCESS_VIEW_DESC>(view.Get(), D3D11_UAV_DIMENSION_TEXTURE2D,
              frame, i, &output, vectors ? std::addressof(texture) : nullptr)) continue;
      if (vectors && texture && policy::VelocityRank(output.format)) {
        if (auto* note = Append()) {
          note->draws = 1;
          note->targets.colors[0] = output;
          note->velocity[0] = std::move(texture);
          Written(*note);
        }
      } else if (auto* note = Append()) note->targets.depth.id = output.id;
    }
    dirty = true;
  }

  void Finish(DepthList& destination) noexcept {
    destination.closed = true;
    destination.vectors = vectors;
    destination.generation = generation;
    destination.incomplete = incomplete;
    destination.notes.swap(notes);
    Reset();
  }

  void Replay(ID3D11DeviceContext* context, Tracker& tracker) const noexcept {
    auto& depth = tracker.depth_source;
    uint64_t drawn_main = 0, drawn_probe = 0;
    for (const auto& note : notes) {
      const auto& target = note.targets.depth;
      if (note.draws) {
        if (note.texture && note.targets.depth_writable) {
          tracker.BindDepth(target, note.texture);
          depth.ListDraw(target);
          if (tracker.probe_depth) tracker.probe_depth->ListDraw(target);
        }
        if (tracker.velocity.enabled && vectors) {
          for (size_t i = 0; i < note.velocity.size(); ++i) {
            if (!note.velocity[i]) continue;
            const auto& color = note.targets.colors[i];
            tracker.velocity.Bind(color, note.velocity[i]);
            if (color.id == tracker.velocity.main) drawn_main = color.id;
            if (color.id == tracker.velocity.other) drawn_probe = color.id;
          }
        }
        // A recorded list has no rebindable immediate draw. Only its
        // actual write into this camera retires the private composite.
        if (tracker.unity) {
          for (const auto& attached : note.targets.colors) tracker.unity->Overwrite(attached.id);
        }
        tracker.Draw(note.targets, note.draws);
      } else {
        const auto* clear = note.clear ? std::addressof(*note.clear) : nullptr;
        // A failed save cannot be replaced by a read of the old contents
        // before this command list executes.
        auto* recorder = note.drawn_here && !note.texture ? nullptr : context;
        tracker.EndDepth(recorder, target.id, clear, false, note.texture.Get());
        // Selection can change between recording and execution. Never
        // substitute pre-list pixels for an uncaptured draw in this list.
        const bool drawn = target.id == drawn_main || target.id == drawn_probe;
        tracker.velocity.Overwrite(drawn && !note.texture ? nullptr : recorder, target.id, note.texture.Get());
        tracker.Transfer(target.id, note.source, note.kind, clear);
      }
    }
  }
};

inline DepthList* Recording(api::command_list* list) noexcept {
  if (!window.Watching() || !scene_feed::Enabled()
      || !list || list->get_device()->get_api() != api::device_api::d3d11) return nullptr;
  auto* notes = list->get_private_data<DepthList>();
  if (!notes) {
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
    if (context->GetType() != D3D11_DEVICE_CONTEXT_DEFERRED) return nullptr;
    try {
      notes = list->create_private_data<DepthList>();
    } catch (const std::bad_alloc&) {
      return nullptr;
    }
  }
  // A failed FinishCommandList has no transfer event. Its next recording
  // must not inherit commands from a list that was never executed.
  if (notes->closing || notes->generation != scene_feed::Generation()) {
    notes->Reset();
    std::lock_guard lock(window.mutex);
    auto* immediate = window.active.load(std::memory_order_relaxed);
    if (!immediate || !window.tracker || !window.Watching()) return nullptr;
    // Only contexts on this device can execute on the observed queue.
    ComPtr<ID3D11Device> recorded_device;
    ComPtr<ID3D11DeviceContext> owner;
    auto* deferred = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
    deferred->GetDevice(&recorded_device);
    recorded_device->GetImmediateContext(&owner);
    if (immediate != owner.Get()) return nullptr;
    notes->vectors = window.tracker->velocity.enabled;
    notes->selection[0].key = window.tracker->velocity.main;
    notes->selection[1].key = window.tracker->velocity.other;
    notes->frame = window.tracker->frame;
    notes->generation = scene_feed::Generation();
  }
  return notes;
}

inline void ListDirty(api::command_list* list) noexcept {
  if (!window.Watching() || !DepthList::live.load(std::memory_order_relaxed)
      || !list || list->get_device()->get_api() != api::device_api::d3d11) return;
  if (auto* notes = list->get_private_data<DepthList>()) notes->dirty = true;
}

inline void CloseList(api::command_list* list) noexcept {
  // Preserve an observed empty list as such, distinct from an unknown one.
  if (auto* notes = Recording(list)) notes->closing = true;
}

inline void ResetList(api::command_list* list) noexcept {
  if (!DepthList::live.load(std::memory_order_relaxed) || list->get_device()->get_api() != api::device_api::d3d11) return;
  if (auto* notes = list->get_private_data<DepthList>()) notes->Reset();
}

inline void DestroyList(api::command_list* list) noexcept {
  if (DepthList::live.load(std::memory_order_relaxed) && list->get_device()->get_api() == api::device_api::d3d11
      && list->get_private_data<DepthList>()) {
    list->destroy_private_data<DepthList>();
  }
}

inline void OnDepthState(api::command_list* list, api::pipeline_stage stages, api::pipeline) noexcept {
  if (stages == api::pipeline_stage::all && window.camera_device.load(std::memory_order_relaxed)) {
    std::lock_guard lock(window.mutex);
    if (Current(list) && window.tracker->depth_source.vertex) window.tracker->depth_source.vertex->buffers.Unbind();
  }
  if (window.watch_depth.load(std::memory_order_relaxed)
      && (stages & api::pipeline_stage::depth_stencil) != api::pipeline_stage{}) {
    if (!Current(list)) return ListDirty(list);
    window.dirty.fetch_or(Window::DEPTH_STATE, std::memory_order_relaxed);
  }
}
inline void OnViewports(api::command_list* list, uint32_t, uint32_t, const api::viewport*) noexcept {
  if (!Current(list)) return ListDirty(list);
  window.dirty.fetch_or(Window::VIEWPORT, std::memory_order_relaxed);
}

struct TransferRegion {
  UINT source = 0, target = 0, slices = 1;
  bool whole = false, discard = false;
  ID3D11Texture2D* saved = nullptr;
};

inline void Transfer(ID3D11DeviceContext* context, ID3D11Resource* dst, ID3D11Resource* src, graph::Kind kind,
                     const float* clear_depth = nullptr, TransferRegion region = {}) noexcept {
  if (!context || !dst || !scene_feed::Enabled()) return;
  D3D11_RESOURCE_DIMENSION type{};
  dst->GetType(&type);
  if (type != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return;
  D3D11_TEXTURE2D_DESC target{};
  static_cast<ID3D11Texture2D*>(dst)->GetDesc(&target);
  if (region.discard && !(target.BindFlags & (D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_RENDER_TARGET
                                               | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE))) return;
  std::lock_guard lock(window.mutex);
  if (!window.tracker || context != window.active.load(std::memory_order_relaxed)) return;
  const auto& frame = window.tracker->frame;
  window.Flush();
  const auto changed = [&](UINT index) {
    const auto mip = index % target.MipLevels;
    const auto width = std::max(1u, target.Width >> mip);
    const auto height = std::max(1u, target.Height >> mip);
    if (!policy::SceneSized(width, height, frame.width, frame.height)) return;
    const auto from = region.whole ? index : region.source;
    auto* input_resource = src;
    if (src) {
      D3D11_TEXTURE2D_DESC input{};
      src->GetType(&type);
      if (type == D3D11_RESOURCE_DIMENSION_TEXTURE2D) static_cast<ID3D11Texture2D*>(src)->GetDesc(&input);
      if (!input.MipLevels || width != std::max(1u, input.Width >> (from % input.MipLevels))
          || height != std::max(1u, input.Height >> (from % input.MipLevels))) input_resource = nullptr;
    }
    const auto destination = internal::SurfaceId(dst, index);
    window.tracker->EndDepth(context, destination, clear_depth, region.discard, region.saved);
    window.tracker->velocity.Overwrite(context, destination);
    window.tracker->Transfer(destination, internal::SurfaceId(input_resource, from),
                             input_resource ? kind : graph::Kind::Clear, clear_depth);
  };
  changed(region.target);
  if (!region.whole && region.slices == 1) return;
  // A view can span both picks, or an entire resource can be discarded.
  // Visit only the observed subresources besides the first slice.
  const auto affected = [&](UINT index) {
    if (index != region.target && (region.whole || (index >= region.target
        && (index - region.target) % target.MipLevels == 0
        && (index - region.target) / target.MipLevels < region.slices))) changed(index);
  };
  affected(window.tracker->depth_source.Subresource(dst));
  if (auto& probe = window.tracker->probe_depth) affected(probe->Subresource(dst));
  window.tracker->velocity.AtResource(dst, affected);
}
inline void ObserveTransfer(api::command_list* list, ID3D11Resource* dst, ID3D11Resource* src, graph::Kind kind,
                            TransferRegion region = {}) noexcept {
  if (auto* context = Current(list)) return Transfer(context, dst, src, kind, nullptr, region);
  auto* recording = Recording(list);
  if (!recording || !dst) return;
  D3D11_RESOURCE_DIMENSION type{};
  dst->GetType(&type);
  if (type != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return;
  if (region.whole) {
    for (auto it = recording->notes.rbegin(); it != recording->notes.rend(); ++it) {
      if (it->draws && it->texture.Get() == dst) {
        region.source = region.target = it->targets.depth.subresource;
        break;
      }
    }
  }
  auto* deferred = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
  if (recording->vectors && (region.whole || region.slices > 1)) {
    D3D11_TEXTURE2D_DESC desc{};
    static_cast<ID3D11Texture2D*>(dst)->GetDesc(&desc);
    for (const auto& item : recording->selection) {
      if (item.texture != dst) continue;
      const UINT subresource = item.surface.subresource;
      if (subresource == region.target) continue;
      if (region.whole || (subresource >= region.target && (subresource - region.target) % desc.MipLevels == 0
          && (subresource - region.target) / desc.MipLevels < region.slices)) {
        recording->Transfer(deferred, item.surface.id, internal::SurfaceId(src, subresource), src ? kind : graph::Kind::Clear);
      }
    }
  }
  recording->Transfer(deferred, internal::SurfaceId(dst, region.target), internal::SurfaceId(src, region.source),
                      src ? kind : graph::Kind::Clear);
}

inline bool OnCopy(api::command_list* list, api::resource src, api::resource dst) noexcept {
  ObserveTransfer(list, reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(dst.handle)),
                  reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(src.handle)), graph::Kind::Copy, {.whole = true});
  return false;
}
inline bool OnCopyRegion(api::command_list* list, api::resource src, uint32_t source, const api::subresource_box* box,
                         api::resource dst, uint32_t target, const api::subresource_box* region, api::filter_mode) noexcept {
  ObserveTransfer(list, reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(dst.handle)),
                  !box && !region ? reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(src.handle)) : nullptr,
                  graph::Kind::Copy, {.source = source, .target = target});
  return false;
}
inline bool OnResolve(api::command_list* list, api::resource src, uint32_t source, const api::subresource_box* box,
                      api::resource dst, uint32_t target, uint32_t x, uint32_t y, uint32_t z, api::format) noexcept {
  const bool whole = !box && !x && !y && !z;
  ObserveTransfer(list, reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(dst.handle)),
                  whole ? reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(src.handle)) : nullptr,
                  graph::Kind::Resolve, {.source = source, .target = target});
  return false;
}
inline TransferRegion ColorRegion(ID3D11Resource* resource, ID3D11View* view) noexcept {
  ComPtr<ID3D11RenderTargetView> rtv;
  ComPtr<ID3D11UnorderedAccessView> uav;
  TargetView target;
  if (SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&rtv)))) {
    D3D11_RENDER_TARGET_VIEW_DESC desc{};
    rtv->GetDesc(&desc);
    if (!target.Read(desc)) return {};
    if (desc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY) target.count = desc.Texture2DArray.ArraySize;
  } else if (SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&uav)))) {
    D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
    uav->GetDesc(&desc);
    if (desc.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2DARRAY) {
      target.mip = desc.Texture2DArray.MipSlice;
      target.slice = desc.Texture2DArray.FirstArraySlice;
      target.count = desc.Texture2DArray.ArraySize;
    } else if (desc.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2D) {
      target.mip = desc.Texture2D.MipSlice;
    } else return {};
  } else {
    return {.whole = true};
  }
  D3D11_TEXTURE2D_DESC desc{};
  static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
  return {.target = D3D11CalcSubresource(target.mip, target.slice, desc.MipLevels), .slices = target.count};
}

inline bool Clear(api::command_list* list, api::resource_view view) noexcept {
  if (view.handle && (Current(list) || window.Watching())) {
    if (!list || list->get_device()->get_api() != api::device_api::d3d11) return false;
    ComPtr<ID3D11Resource> resource;
    auto* target = reinterpret_cast<ID3D11View*>(static_cast<uintptr_t>(view.handle));
    target->GetResource(&resource);
    ObserveTransfer(list, resource.Get(), nullptr, graph::Kind::Clear, ColorRegion(resource.Get(), target));
  }
  return false;
}
inline void EndDepthSegment(ID3D11DeviceContext* context, ID3D11DepthStencilView* dsv, const float* clear,
                            bool discard, ID3D11Texture2D* saved = nullptr) noexcept {
  if (!context || !dsv) return;
  D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
  dsv->GetDesc(&desc);
  TargetView selection;
  if (!selection.Read(desc)) return;
  ComPtr<ID3D11Resource> resource;
  dsv->GetResource(&resource);
  D3D11_TEXTURE2D_DESC texture{};
  static_cast<ID3D11Texture2D*>(resource.Get())->GetDesc(&texture);
  const auto index = D3D11CalcSubresource(selection.mip, selection.slice, texture.MipLevels);
  Transfer(context, resource.Get(), nullptr, graph::Kind::Clear, clear,
           {.target = index, .slices = selection.count, .discard = discard, .saved = saved});
}

inline void ClearDepth(api::command_list* list, api::resource_view view, const float* depth,
                       uint32_t rects, ID3D11Texture2D* saved = nullptr) noexcept {
  if (!depth || !view.handle) return;
  auto* dsv = reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(view.handle));
  if (auto* context = Current(list)) {
    EndDepthSegment(context, dsv, rects ? nullptr : depth, false, saved);
  } else if (auto* notes = Recording(list)) {
    auto* deferred = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
    notes->Clear(deferred, dsv, rects ? nullptr : depth);
  }
}

inline void UnityDepthClear(ID3D11DeviceContext* context, ID3D11DepthStencilView* dsv,
                            const float* depth, const uint8_t* stencil) noexcept {
  std::lock_guard lock(window.mutex);
  if (context == window.active.load(std::memory_order_relaxed) && window.tracker && window.tracker->unity) {
    window.tracker->unity->overlay.ClearDepth(context, dsv, depth, stencil);
    window.tracker->unity->screen_ui.ClearDepth(context, dsv, depth, stencil);
  }
}

inline bool OnClearDepth(api::command_list* list, api::resource_view view, const float* depth, const uint8_t* stencil,
                         uint32_t rects, const api::rect*) noexcept {
  if (!rects && view.handle && window.watch_ui.load(std::memory_order_acquire)) {
    if (auto* context = Current(list))
      UnityDepthClear(context, reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(view.handle)), depth, stencil);
  }
  ClearDepth(list, view, depth, rects);
  return false;
}

inline void OnDiscard(api::command_queue* queue, ID3D11Resource* resource, ID3D11View* view) noexcept {
  if (!window.Watching() || !scene_feed::Enabled()) return;
  auto* context = Current(queue->get_immediate_command_list());
  if (!context) return;
  if (!resource) {
    window.dirty.fetch_or(Window::ALL, std::memory_order_relaxed);
    return;
  }
  if (!view) {
    Transfer(context, resource, nullptr, graph::Kind::Clear, nullptr, {.whole = true, .discard = true});
    return;
  }
  ComPtr<ID3D11DepthStencilView> dsv;
  if (SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&dsv)))) {
    EndDepthSegment(context, dsv.Get(), nullptr, true);
  } else {
    auto region = ColorRegion(resource, view);
    region.discard = true;
    Transfer(context, resource, nullptr, graph::Kind::Clear, nullptr, region);
  }
}

inline bool OnClearColor(api::command_list* list, api::resource_view view, const float*, uint32_t, const api::rect*) noexcept {
  return Clear(list, view);
}
inline bool OnClearUint(api::command_list* list, api::resource_view view, const uint32_t*, uint32_t, const api::rect*) noexcept {
  return Clear(list, view);
}
inline void NoteCommand(ID3D11DeviceContext* context, api::indirect_command type, bool secondary,
                        const DepthList* notes = nullptr) noexcept {
  if (!context) return;
  using Type = api::indirect_command;
  const bool unsupported = secondary ? !notes || notes->incomplete
                                     : type != Type::draw && type != Type::draw_indexed && type != Type::dispatch;
#if !defined(NR_NEXUS_DEV_CONTROL)
  if (!secondary && !unsupported) return;
#endif
  std::lock_guard lock(window.mutex);
  if (window.tracker && context == window.active.load(std::memory_order_relaxed)) {
#if defined(NR_NEXUS_DEV_CONTROL)
    window.commands.Add(type, secondary);
    auto& summary = window.tracker->summary;
    const auto* command = summary.commands.Add(type, secondary);
    if (!*summary.first_command) {
      summary.first_command = command;
      summary.before_probe = !summary.probes;
    }
#endif
    if (secondary) {
      window.Flush();
      window.dirty.store(Window::ALL, std::memory_order_relaxed);
      if (notes && !notes->incomplete) notes->Replay(context, *window.tracker);
      if (auto& camera = window.tracker->depth_source.vertex) camera->buffers.Unbind();
    }
    if (unsupported) {
      // ReShade's execute notification alone cannot replay all bindings.
      if (auto& camera = window.tracker->depth_source.vertex) {
        camera->buffers.Unknown();
      }
      window.tracker->scene.trace.Invalidate("unobserved_commands");
      window.dirty.store(Window::ALL, std::memory_order_relaxed);
    }
  }
}
inline void OnExecute(api::command_list* list, api::command_list* secondary) noexcept {
  const bool observed = DepthList::live.load(std::memory_order_relaxed) != 0;
  if ((!observed && !window.active.load(std::memory_order_relaxed)) || !list || !secondary
      || list->get_device()->get_api() != api::device_api::d3d11) return;
  auto* notes = observed ? secondary->get_private_data<DepthList>() : nullptr;
  if (auto* context = Current(list)) {
    if (!scene_feed::Enabled()) return;
    if (notes && (!notes->closed || notes->generation != scene_feed::Generation())) notes = nullptr;
    NoteCommand(context, api::indirect_command::unknown, true, notes);
  } else if (notes && !notes->closed) {
    // ReShade reports (new list, recording context) at FinishCommandList
    // and (executing context, finished list) before ExecuteCommandList.
    if (!notes->generation || notes->generation != scene_feed::Generation() || !scene_feed::Enabled()) return notes->Reset();
    try {
      notes->Finish(*list->create_private_data<DepthList>());
    } catch (const std::bad_alloc&) {
      notes->Reset();
    }
  } else if (notes) {
    if (auto* outer = Recording(list)) {
      auto* deferred = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(list->get_native()));
      outer->Executing(deferred, *notes);
    }
  }
}

}  // namespace renodx::addons::dlss5::scene_feed::dx11::discovery
