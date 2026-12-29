/* Copyright (C) 2026. SPDX-License-Identifier: MIT AND LicenseRef-Luma-NonCommercial */
// Adapted from MFG Unlocker v1.8.2 live_d3d11.cpp, State::CopyDepth,
// State::CloseStats and ComparesDepth. Copyright (c) 2026 Michael Robles (MIT).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <new>
#include <numeric>
#include <optional>
#include <utility>

#include "scene_depth_direction.hpp"
#include "scene_inputs_dx11.hpp"
#include "../bridge/scene_camera_look11.hpp"
#include "../bridge/scene_reprojection.hpp"
#include "../third_party/mfg-unlocker/source/native/scene_feed/live_policy.h"

namespace renodx::addons::dlss5::scene_feed::dx11::discovery {

struct DepthProjection {
  bridge::SceneProjection camera;
  bool reversed = scene_depth::NORMALIZED_INVERTED;  // Camera convention for decoded temporal inputs.
  bridge::camera_vs::Sample11 sample;
};

// The projection relation for a packed scene alpha is adapted from the
// Luma Framework BL2/TPS camera reader, Copyright (c) 2024+ Filippo Tarpini.
// This portion is non-commercial. See ../database/sources/luma-license.md.
// The VS reader has already checked that the Z and W axes are parallel.
// With an affine view, Zclip = A * Wclip + B, including a translated origin.
inline std::array<float, 2> DepthFromW(const bridge::SceneProjection& camera,
                                     DepthEncoding encoding = DepthEncoding::LINEAR_W) noexcept {
  const auto& matrix = camera.world_to_clip;
  const auto* w = matrix.data() + 12;
  const double length_squared = std::inner_product(w, w + 3, w, 0.);
  if (!(length_squared > 0.)) return {};
  const double a = std::inner_product(w, w + 3, matrix.data() + 8, 0.) / length_squared;
  double b = matrix[11] - a * matrix[15];
  // A scalar view-space distance is measured along the camera's unit
  // forward axis. A uniformly scaled VP must give the same device Z.
  if (encoding == DepthEncoding::LINEAR_X) {
    b /= std::sqrt(length_squared);
  }
  // A valid near plane has positive W. The sign of B gives the Z direction.
  if (!((b < 0. && a > 0.) || (b > 0. && a < 1.))) return {};
  const std::array<float, 2> result{static_cast<float>(a), static_cast<float>(b)};
  if (!std::isfinite(result[0]) || !std::isfinite(result[1])) return {};
  return result;
}

// The exporter can already own the selected depth. Its missing pose
// can still be filled from the draws of that exact allocation or snapshot.
struct DepthExport {
  ID3D11Texture2D* texture = nullptr;
  bridge::SceneProjection* camera = nullptr;
  bridge::camera_vs::Sample11* sample = nullptr;
  bool relearn_camera = false;
};

// A private copy of this application's depth plane. The native DSV and
// texture may be cleared or released before a consumer is ready.
struct DepthImage {
  ComPtr<ID3D11Texture2D> copy, normalized;
  // The Present comparison may have produced the exact consumer plane.
  // Keep it separate from the texture owned by the dedicated decoder.
  ComPtr<ID3D11Texture2D> audited;
  uint32_t audited_width = 0, audited_height = 0;
  ComPtr<ID3D11ShaderResourceView> plane;
  ComPtr<ID3D11UnorderedAccessView> output;
  ComPtr<ID3DDeviceContextState> state;
  ComPtr<ID3D11ComputeShader> decode;
  ComPtr<ID3D11Buffer> constants;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DepthEncoding encoding = DepthEncoding::DEVICE;
  std::array<float, 2> depth_from_w{};
  DXGI_SAMPLE_DESC samples{1, 0};
  ::scene_feed::live_policy::SceneRegion active;
  uint32_t output_width = 0, output_height = 0;
  bool borrowed = false;
  std::optional<bool> reversed;
  bool decoded = false;
  bridge::SceneProjection camera;
  bridge::camera_vs::Sample11 sample;
  using Transform = std::optional<std::array<float, 11>>;
  Transform clip_to_previous;

  bool AdvanceCamera(bridge::CameraHistory& history, const bridge::SceneProjection& pose, bool same_z,
                     uint64_t sequence, float (&out)[11]) const noexcept {
    if (clip_to_previous && history.sequence && history.sequence == sequence - 1) {
      std::ranges::copy(*clip_to_previous, out);
      if (same_z || ::scene_feed::live_policy::MirrorCameraDepth(out, out)) {
        // Each consumer advances its own absolute history. The matched
        // shader supplied this interval, so skip the duplicate inversion.
        history.AdvanceRaw(pose, sequence, 0, out);
        return true;
      }
    }
    return history.Advance(pose, same_z, sequence, sequence - 1, out);
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  bridge::camera_vs::Tally::Evidence camera_evidence;
#endif
};

namespace depth_policy = ::scene_feed::live_policy;

// Shader-readable float copies keep the exact view type. R16_FLOAT
// shares a storage family with D16, but has a different bit interpretation.
inline DXGI_FORMAT DepthPlaneFormat(DXGI_FORMAT format) noexcept {
  if (LinearViewDepthFormat(format) || format == DXGI_FORMAT_R16G16B16A16_FLOAT) return format;
  return depth_policy::DepthReadFormat(format);
}

// A pair is local to this source frame. The key names the game's field,
// including a logical rotation, not the private texture used to deliver it.
struct LiveField {
  uint64_t key = 0;
  Surface surface;
  ComPtr<ID3D11Texture2D> image;
  ComPtr<ID3D11ShaderResourceView> view;
  depth_policy::SceneRegion active;
  std::optional<bool> reversed;
  explicit operator bool() const noexcept { return view != nullptr; }
};

struct LivePairs {
  LiveField motion, depth, other_motion, other_depth;
};

inline std::optional<bool> DepthWriteDirection(ID3D11DeviceContext* context, bool& writable) noexcept {
  writable = true;
  ComPtr<ID3D11DepthStencilState> state;
  context->OMGetDepthStencilState(&state, nullptr);
  if (!state) return false;  // D3D11 default: LESS and all depth bits writable.
  D3D11_DEPTH_STENCIL_DESC desc{};
  state->GetDesc(&desc);
  const auto compare = desc.DepthFunc;
  writable = desc.DepthEnable && desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL
      && compare != D3D11_COMPARISON_NEVER && compare != D3D11_COMPARISON_EQUAL;
  if (!writable) return std::nullopt;
  if (compare == D3D11_COMPARISON_LESS || compare == D3D11_COMPARISON_LESS_EQUAL) return false;
  if (compare == D3D11_COMPARISON_GREATER || compare == D3D11_COMPARISON_GREATER_EQUAL) return true;
  return std::nullopt;
}

// MFG Unlocker v1.8.2, State::CopyWhole and State::CopyDepth. A deferred
// context must record the same operation before its own clear.
inline D3D11_TEXTURE2D_DESC DepthCopyDesc(ID3D11Texture2D* texture, const Surface& surface) noexcept {
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  const bool typed = surface.depth_encoding != DepthEncoding::DEVICE || surface.format == DXGI_FORMAT_R16_FLOAT;
  return {.Width = surface.width, .Height = surface.height, .MipLevels = 1, .ArraySize = 1,
          .Format = (typed ? surface.format : depth_policy::DepthCopyFormat(surface.format)),
          .SampleDesc = desc.SampleDesc,
          .BindFlags = D3D11_BIND_SHADER_RESOURCE};
}

inline void CopyWhole(ID3D11DeviceContext* context, ID3D11Texture2D* destination,
                      ID3D11Texture2D* source, UINT subresource) noexcept {
  ComPtr<ID3D11Predicate> predicate;
  BOOL expected = FALSE;
  context->GetPredication(&predicate, &expected);
  if (predicate) context->SetPredication(nullptr, FALSE);
  context->CopySubresourceRegion(destination, 0, 0, 0, 0, source, subresource, nullptr);
  if (predicate) context->SetPredication(predicate.Get(), expected);
}

class DepthSource {
  depth_policy::DepthPicker picker_;
  depth_policy::DepthTurns turns_;
  depth_policy::SegmentCapture segments_{depth_policy::kMinSceneDraws};
  uint64_t expected_ = 0, selected_ = 0;
  ComPtr<ID3D11Texture2D> source_;
  Surface surface_;
  struct SampledPose {
    bridge::SceneProjection camera;
    DepthImage::Transform clip_to_previous;
  };
  std::optional<SampledPose> sampled_camera_;
  depth_policy::SceneRegion region_;
  std::optional<bool> direction_;
  bool invalid_ = false, copied_ = false, current_copy_ = false;

  // MFG Unlocker live_d3d11.cpp, CopyDepth/CopyWhole. A copy already
  // recorded for this exact clear is also a suitable private depth plane.
  bool CopyDepth(ID3D11DeviceContext* context, bool pre_clear = false, ID3D11Texture2D* shared = nullptr) noexcept {
    if (!source_ || invalid_) return false;
    const bool packed = surface_.depth_encoding != DepthEncoding::DEVICE;
    const auto coefficients = (packed && sampled_camera_ ? DepthFromW(sampled_camera_->camera, surface_.depth_encoding)
                                                        : std::array<float, 2>{});
    if (packed && !coefficients[1]) return false;
    const auto copy = DepthCopyDesc(source_.Get(), surface_);
    if (copy.Format == DXGI_FORMAT_UNKNOWN) return false;
    if (!image.plane || image.width != copy.Width || image.height != copy.Height || image.format != copy.Format
        || image.samples.Count != copy.SampleDesc.Count || image.samples.Quality != copy.SampleDesc.Quality
        || (shared ? shared != image.copy.Get() : image.borrowed)) {
      // List-private copies change address on every new recording. The
      // normalization resources belong to this device and output extent.
      if ((copy.SampleDesc.Count > 1) != (image.samples.Count > 1)) image.decode.Reset();
      image.copy.Reset();
      image.plane.Reset();
      image.borrowed = false;
      D3D11_SHADER_RESOURCE_VIEW_DESC view{.Format = DepthPlaneFormat(surface_.format),
                                           .ViewDimension = copy.SampleDesc.Count > 1
                                               ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D};
      if (copy.SampleDesc.Count == 1) view.Texture2D.MipLevels = 1;
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      if (shared) {
        image.copy = shared;
        image.borrowed = true;
      } else if (FAILED(device->CreateTexture2D(&copy, nullptr, &image.copy))) {
        return false;
      }
      if (FAILED(device->CreateShaderResourceView(image.copy.Get(), &view, &image.plane))) return false;
      image.width = copy.Width;
      image.height = copy.Height;
      image.format = copy.Format;
      image.samples = copy.SampleDesc;
    }
    if (!shared) CopyWhole(context, image.copy.Get(), source_.Get(), surface_.subresource);
    image.active = region_;
    image.encoding = surface_.depth_encoding;
    image.depth_from_w = coefficients;
    if (packed) {
      image.reversed = coefficients[1] > 0.f;
      image.camera = sampled_camera_->camera;
      image.clip_to_previous.reset();
      image.sample = {};
#if defined(NR_NEXUS_DEV_CONTROL)
      image.camera_evidence = {.armed = true, .selected = true};
#endif
    } else {
      image.reversed = direction_;
      CaptureCamera(pre_clear);
    }
    image.decoded = false;
    return true;
  }

  void CaptureCamera(bool pre_clear) noexcept {
    image.camera = vertex ? vertex->Bindings().Pick(vertex->draws) : bridge::SceneProjection{};
#if defined(NR_NEXUS_DEV_CONTROL)
    // A clear ends the draw tally before Present can report it.
    image.camera_evidence = vertex ? vertex->draws.evidence : bridge::camera_vs::Tally::Evidence{};
    image.camera_evidence.armed = !!vertex;
    image.camera_evidence.selected = static_cast<bool>(image.camera);
#endif
    if (!image.camera && sampled_camera_) image.camera = sampled_camera_->camera;
    image.clip_to_previous = sampled_camera_ ? sampled_camera_->clip_to_previous : std::nullopt;
    if (vertex) {
      image.sample = vertex->looks.Finish(vertex->Bindings(), region_.width, region_.height,
                                          static_cast<bool>(image.camera), pre_clear);
#if defined(NR_NEXUS_DEV_CONTROL)
      vertex->looks.Describe(image.camera_evidence);
#endif
    }
  }

 public:
  struct VertexCamera {
    bridge::camera_vs::Observer buffers;
    bridge::camera_vs::Observer* shared = nullptr;
    bridge::camera_vs::Observer& Bindings() noexcept { return shared ? *shared : buffers; }
    bridge::camera_vs::Tally draws;
    bridge::camera_vs::Looks11 looks;

    // The graph owns one contiguous application stream. Only in-process
    // readers need local UVs. Bridge retains its own output history.
    bridge::CameraHistory history;
    ComPtr<ID3D11Texture2D> motion, coverage;
    ComPtr<ID3D11UnorderedAccessView> vectors, mask;
    uint32_t width = 0, height = 0;
    uint64_t published = 0;

    bool Prepare(ID3D11Device* device, uint32_t w, uint32_t h) noexcept {
      if (width == w && height == h && vectors && mask) return true;
      width = height = 0;
      const auto create = [&](DXGI_FORMAT format, auto& texture, auto& view) {
        D3D11_TEXTURE2D_DESC desc{.Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .Format = format,
                                  .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, texture.ReleaseAndGetAddressOf()))
            && SUCCEEDED(device->CreateUnorderedAccessView(texture.Get(), nullptr, view.ReleaseAndGetAddressOf()));
      };
      if (!create(DXGI_FORMAT_R16G16_FLOAT, motion, vectors) || !create(DXGI_FORMAT_R8_UINT, coverage, mask)) return false;
      width = w;
      height = h;
      return true;
    }
  };
  std::unique_ptr<VertexCamera> vertex;
  DepthImage image;
  ID3D11DeviceContext* owner = nullptr;
  bool enabled = false, following = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  struct Observation {
    uint32_t targets = 0, draws = 0;
    bool bound = false, picked = false, visible = false, invalid = false, copied = false, pre_clear = false;
    bridge::camera_vs::Tally::Evidence camera;
  } observation;
#endif

  void Begin(bool requested, bool need_camera = false) noexcept {
    if (!requested) {
      if (enabled) *this = {};
      return;
    }
    if (!need_camera) vertex.reset();
    else if (!vertex) vertex.reset(new (std::nothrow) VertexCamera{});
    else {
      vertex->draws = {};
      vertex->looks.Begin();
    }
    image.sample = {};
    image.clip_to_previous.reset();
    image.audited.Reset();
    enabled = true;
    following = false;
    owner = nullptr;
    selected_ = 0;
    source_.Reset();
    sampled_camera_ = {};
    direction_ = {};
    copied_ = invalid_ = current_copy_ = false;
  }

  // Geometry records can be coalesced. Sample the actual VS binding at
  // the draw, before another upload or descriptor change can replace it.
  void CameraDraw(ID3D11DeviceContext* context, const Surface& depth) noexcept {
    if (!vertex || depth.id != selected_ || !source_) return;
    vertex->looks.Draw(context, vertex->Bindings(), vertex->draws, depth.width, depth.height);
  }

  // A deferred writer has its own constant bindings. The previous
  // immediate draw's VS sample does not describe that writer's pose.
  void ListDraw(const Surface& depth) noexcept {
    if (!vertex || depth.id != selected_) return;
    vertex->draws = {};
    vertex->looks.Begin();
  }

  bool NeedsResource() const noexcept { return enabled && !selected_; }

  // Only the geometry writer of this color plane may supply its projection.
  // A prior segment's GPU sample can teach the VS layout, never the pose.
  bridge::SceneProjection CurrentCamera(uint64_t matched_dsv) const noexcept {
    if (!matched_dsv || selected_ != matched_dsv || !source_ || invalid_ || !vertex) return {};
    const auto camera = (current_copy_ ? image.camera : vertex->Bindings().Pick(vertex->draws));
    if (!DepthFromW(camera)[1]) return {};
    return camera;
  }

  // One resource per channel. A probe owns its own segment, raw depth
  // direction, private copy and the camera of that exact draw interval.
  uint64_t Selected() const noexcept { return selected_; }
  uint64_t Expected() const noexcept { return expected_; }
  void Expect(uint64_t key) noexcept { expected_ = key; }
  LiveField Field(uint64_t key) const noexcept {
    if (!key || key != selected_ || !copied_) return {};
    auto plane = surface_;
    plane.mip = plane.subresource = 0;
    return {key, plane, image.copy, image.plane, image.active, image.reversed};
  }

  // Each game reference is dropped when this frame closes.
  // A prediction only controls which surface to copy. It never attests it.
  void Bind(const Surface& depth, ComPtr<ID3D11Texture2D> texture, const Frame& frame) noexcept {
    if (!enabled || selected_ || !depth.id || (expected_ && expected_ != depth.id) || !texture
        || !depth.depth_stencil || !depth_policy::DepthFormat(depth.format)
        || !depth_policy::SceneSized(depth.width, depth.height, frame.width, frame.height)) return;
    if (surface_.id != depth.id) segments_.Reset();
    selected_ = depth.id;
    surface_ = depth;
    source_ = std::move(texture);
  }

  // A confirmed shader input can name a different DSV from the first
  // draw, or a shader-readable copy of Z. Reuse this channel's normal
  // segment and resource lifetime without borrowing the first DSV's pose.
  void Sampled(Surface depth, const ComPtr<ID3D11Texture2D>& texture, uint32_t draws,
               std::optional<bool> direction, depth_policy::SceneRegion region,
               const bridge::SceneProjection& pose = {}) noexcept {
    if (!enabled || selected_ || !texture) return;
    if (depth.depth_encoding == DepthEncoding::DEVICE) {
      depth.format = depth_policy::HandedDepthFormat(depth.format);
      if (!depth_policy::DepthFormat(depth.format) && depth.format != DXGI_FORMAT_R16_FLOAT) return;
    } else {
      if (!pose || depth.samples != 1) return;
      if (depth.depth_encoding == DepthEncoding::LINEAR_X) {
        if (!LinearViewDepthFormat(depth.format)) return;
      } else if (depth.format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
        return;
      }
      sampled_camera_ = SampledPose{pose, {}};
    }
    segments_.Reset();
    selected_ = depth.id;
    surface_ = depth;
    source_ = texture;
    Draw(depth, draws, direction, true, region);
  }

  // The current SRV can already be tracked as a DSV. Preserve any camera
  // from its geometry writer and never attach this pose to an older copy.
  void SampledCamera(const bridge::SceneProjection& pose, DepthImage::Transform pair = {}) noexcept {
    if (invalid_ || !source_ || surface_.depth_encoding != DepthEncoding::DEVICE) return;
    sampled_camera_ = SampledPose{pose, pair};
    if (current_copy_) {
      if (!image.camera) image.camera = pose;
      image.clip_to_previous = pair;
    }
  }

  void Draw(const Surface& depth, uint32_t draws, std::optional<bool> direction, bool consistent,
            depth_policy::SceneRegion region) noexcept {
    if (depth.id != selected_ || !source_) return;
    if (!consistent || (direction_ && direction && direction_ != direction)) invalid_ = true;
    if (direction) direction_ = direction;
    region_ = region;
    if (draws) {
      current_copy_ = false;
      if (surface_.depth_encoding == DepthEncoding::DEVICE) sampled_camera_.reset();
    }
    segments_.Draw(draws);
  }

  // ScaleBinding compares the scaled camera viewport to the selected
  // depth segment before it incurs a copy, including a pre-clear sample.
  depth_policy::SceneRegion ScaleRegion() const noexcept {
    if (!enabled || !source_) return {};
    if (!invalid_ && segments_.Pending() > segments_.CapturedDraws()) return region_;
    return copied_ ? image.active : depth_policy::SceneRegion{};
  }

  // The temporal pass is an earlier reader of this same selected depth.
  // Leave the segment open for further draws or the game's next clear.
  uint64_t AtTemporalPass(ID3D11DeviceContext* context, uint64_t sampled) noexcept {
    if (!source_ || (sampled && selected_ != sampled)) return 0;
    if (!invalid_ && segments_.Pending() > segments_.CapturedDraws() && !current_copy_) {
      current_copy_ = CopyDepth(context);
      copied_ |= current_copy_;
    }
    return copied_ ? selected_ : 0;
  }

  // At the camera event, UI draws have not yet reused the attachment.
  // Keep the chosen segment. Present still resolves its output normally.
  uint64_t EndCamera(ID3D11DeviceContext* context) noexcept {
    const auto id = AtTemporalPass(context, 0);
    if (id) source_.Reset();
    return id;
  }

  // Whole-resource discards and copies affect the selected slice too.
  UINT Subresource(ID3D11Resource* resource) const noexcept {
    return resource == source_.Get() ? surface_.subresource : 0;
  }

  void Overwrite(ID3D11DeviceContext* context, uint64_t target, const float* clear, bool discard = false,
                 ID3D11Texture2D* shared = nullptr) noexcept {
    if (target != selected_ || !source_) return;
    // A shorter, later segment must not destroy the best pre-clear image.
    // The clear value identifies the next segment, not the saved segment.
    if (current_copy_ && vertex) vertex->looks.Preserve(image.sample);
    if (segments_.EndSegment()) copied_ = current_copy_ || (context && CopyDepth(context, true, shared));
    current_copy_ = false;
    if (surface_.depth_encoding == DepthEncoding::DEVICE) sampled_camera_.reset();
    direction_ = clear ? scene_depth::FromClear(*clear, direction_) : std::nullopt;
    invalid_ = !clear && !discard;
    if (vertex) vertex->draws = {};
  }

  uint64_t Finish(ID3D11DeviceContext* context, const depth_policy::DepthUse* uses, size_t count,
                  uint64_t displayed_depth, uint64_t isolated_depth = 0,
                  DepthExport available = {}, uint64_t preferred = 0, bool other_output = false,
                  bool confirmed_slot = false) noexcept {
    // CloseStats uses the graph as a preference for the depth picker. An
    // opaque post-process can hide the color path after a valid DSV copy.
    const bool predicted = turns_.Turns() && selected_ && picker_.Main();
    if (!preferred) preferred = displayed_depth;
    const auto turn = (confirmed_slot ? 0 : turns_.Update(uses, count, preferred));
    const bool on_turn = predicted && turn;
    const auto main = (confirmed_slot ? displayed_depth : on_turn ? picker_.Main() : picker_.Update(uses, count, preferred));
    const auto direct = displayed_depth ? displayed_depth : isolated_depth;
    // The graph may prefer a different known depth; without that evidence,
    // the upstream picker still identifies a usable current depth segment.
    const auto depth = direct ? direct : (other_output ? 0 : (on_turn ? selected_ : main));
    // The picker retains the last target through gaps. Only a live
    // alternative should keep the discovery window out of cooldown.
    following = depth && selected_ != depth && std::any_of(uses, uses + count, [depth](const auto& use) {
      return use.key == depth;
    });
    expected_ = turn ? turn : (direct ? direct : main);
    // The draw threshold ranks likely scene targets. A live, directly
    // identified depth can also come from one instanced geometry draw.
    bool capture = segments_.EndSegment(true);
    if (!capture && direct && selected_ == direct) {
      capture = std::any_of(uses, uses + count, [direct](const auto& use) {
        return use.key == direct && use.draws < depth_policy::kMinSceneDraws;
      });
    }
    // A live, full-size export of this very subresource (or our saved
    // segment) already has the correct mapping. A visible resource with a
    // different identity or viewport takes precedence over a heuristic.
    const auto& region = capture ? region_ : image.active;
    const bool same = capture ? available.texture == source_.Get() && !surface_.subresource
                              : copied_ && available.texture == image.copy.Get();
    const bool reuse = available.texture && (!direct || (same && !region.part));
    if (same && available.texture && !region.part && (vertex || sampled_camera_ || (!capture && image.camera))) {
      if (available.camera && !*available.camera) {
        if (capture && !current_copy_) CaptureCamera(false);
        *available.camera = image.camera;
        if (available.sample && !available.sample->values) *available.sample = image.sample;
      }
      if (available.relearn_camera && vertex) vertex->looks.Relearn();
    }
    if (capture) copied_ = !reuse && selected_ && selected_ == depth && (current_copy_ || CopyDepth(context));
    segments_.EndFrame();
    const bool deliver = !reuse && copied_ && selected_ == depth;
    if (vertex) vertex->looks.Seal();
    source_.Reset();
    owner = context;
#if defined(NR_NEXUS_DEV_CONTROL)
    observation = {.targets = static_cast<uint32_t>(count), .bound = !!selected_, .picked = selected_ && selected_ == depth,
                   .visible = !!displayed_depth, .invalid = invalid_, .copied = copied_, .pre_clear = copied_ && !capture};
    if (copied_) observation.camera = image.camera_evidence;
    for (size_t i = 0; i < count; ++i) {
      if (uses[i].key == selected_) observation.draws = uses[i].draws;
    }
#endif
    return deliver ? selected_ : 0;
  }
};

}  // namespace renodx::addons::dlss5::scene_feed::dx11::discovery
