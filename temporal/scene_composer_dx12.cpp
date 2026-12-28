/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "scene_composer_dx12.hpp"

// One translation unit gives each Nexus guide stream its own upstream
// Composer, without the singleton used by the upstream swap-chain host.
#include <scene_feed/live_compose.cpp>

namespace renodx::addons::dlss5::temporal_backend::dx12 {
namespace {
namespace feed = ::scene_feed;
namespace policy = feed::live_policy;

struct Picture {
  uint64_t discovery = 0, generation = 0, sequence = 0;
  uint32_t left = 0, top = 0, width = 0, height = 0;
  bool jitter = false;
  float u = 0, v = 0;

  bool Follows(const Picture& previous) const noexcept {
    return discovery == previous.discovery && generation == previous.generation && sequence == previous.sequence + 1
        && left == previous.left && top == previous.top && width == previous.width && height == previous.height;
  }
};

bool Region(uint32_t size, float offset, float scale, uint32_t& first, uint32_t& count) noexcept {
  if (!std::isfinite(offset) || !std::isfinite(scale) || offset < 0.f || scale <= 0.f || offset > 1.f || scale > 1.f) return false;
  first = static_cast<uint32_t>(std::lround(static_cast<double>(size) * offset));
  count = static_cast<uint32_t>(std::lround(static_cast<double>(size) * scale));
  return count && count <= size - first;
}

feed::live::SceneCapture Capture(const FrameDx12& frame, const SceneMotionDx12* scene, const SparseMotionDx12* sparse) noexcept {
  feed::live::SceneCapture capture;
  if (frame.native_depth) {
    const auto desc = frame.native_depth->GetDesc();
    capture.depthRead = NativeDepthSrvFormat(desc);
    if (capture.depthRead != DXGI_FORMAT_UNKNOWN
        && Region(static_cast<uint32_t>(desc.Width), frame.depth_view_offset_x, frame.depth_view_scale_x,
                  capture.depthLeft, capture.depthWidth)
        && Region(desc.Height, frame.depth_view_offset_y, frame.depth_view_scale_y, capture.depthTop, capture.depthHeight)) {
      capture.depth = frame.native_depth;
      capture.depthFresh = capture.reversedKnown = true;
      capture.reversed = frame.native_depth_inverted;
    }
  }
  if (scene && capture.depth) {
    capture.gameCameraKnown = true;
    std::copy_n(scene->camera, 11, capture.gameCamera);
  }
  if (sparse && capture.depth) {
    capture.velocity = sparse->packed;
    capture.velocityFormat = sparse->format;
    capture.velocityWidth = sparse->width;
    capture.velocityHeight = sparse->height;
    capture.velocityFresh = true;
  } else if (scene && capture.depth && frame.native_motion) {
    const auto desc = frame.native_motion->GetDesc();
    if (Region(static_cast<uint32_t>(desc.Width), frame.motion_view_offset_x, frame.motion_view_scale_x,
               capture.velocityLeft, capture.velocityWidth)
        && Region(desc.Height, frame.motion_view_offset_y, frame.motion_view_scale_y, capture.velocityTop, capture.velocityHeight)) {
      capture.velocity = frame.native_motion;
      capture.velocityFormat = scene->velocity_format;
      capture.velocityFresh = true;
    }
  }
  return capture;
}
}  // namespace

struct SceneComposer::State {
  feed::compose::Composer engine;
  Picture previous, pending;
  ID3D12Resource* pending_picture = nullptr;
  bool recorded = false, layers = false;
  float lens_fov = 0.f;

  ~State() { engine.Destroy(); }
};

bool SceneComposer::Record(ID3D12Device* device, const FrameDx12& frame, const SceneMotionDx12* scene,
                           uint64_t discovery_generation, SceneCompositionDx12* output, const SparseMotionDx12* sparse) noexcept {
  if (!output) return false;
  *output = {};
  if (!device || !frame.color || !frame.commands || frame.media_body.sample || (frame.native_motion && !scene && !sparse)) return false;
  const auto capture = Capture(frame, scene, sparse);
  // Leave the existing packed-vector/retained-depth reader in charge when
  // the view cannot be expressed as an upstream capture.
  if ((scene || sparse) && (!capture.depth || (frame.native_motion && !capture.velocity))) return false;
  if (!state_) {
    try {
      auto state = std::make_shared<State>();
      const char* reason = nullptr;
      if (!state->engine.Create(device, reason)) return false;
      state_ = std::move(state);
    } catch (...) {
      return false;
    }
  }
  auto& state = *state_;
  const auto desc = frame.color->GetDesc();
  const bool cropped = frame.visible_width && frame.visible_height;
  const Picture current{
      discovery_generation, frame.source_generation, frame.source_sequence,
      cropped ? frame.visible_x : 0u, cropped ? frame.visible_y : 0u,
      cropped ? frame.visible_width : static_cast<uint32_t>(desc.Width), cropped ? frame.visible_height : desc.Height,
      frame.native_jitter_known && std::isfinite(frame.native_jitter_u) && std::isfinite(frame.native_jitter_v),
      frame.native_jitter_u, frame.native_jitter_v};
  const bool follows = !frame.reset && !state.recorded && current.Follows(state.previous);
  if (!follows) {
    state.engine.ResetHistory(true);
    state.engine.ForgetLens();
    state.layers = false;
    state.lens_fov = 0.f;
  }
  // Collect only retired fits. The current commands never wait on readback.
  feed::compose::FillReport report;
  if (state.engine.CollectFill(report)) {
    state.layers = report.layerTexels != 0;
    state.lens_fov = report.lensFov;
  }
  const auto decision = policy::Decide({.attached = true, .depth = capture.depthFresh, .candidate = capture.velocityFresh,
      .audit = capture.velocityFresh ? policy::AuditState::eProven : policy::AuditState::eLearning,
      .pictureOnly = true, .pictureCamera = true});
  feed::compose::Inputs inputs;
  inputs.scene = &capture;
  inputs.color = frame.color;
  inputs.colorState = frame.color_state;
  inputs.colorLeft = current.left;
  inputs.colorTop = current.top;
  inputs.colorWidth = current.width;
  inputs.colorHeight = current.height;
  inputs.motion = decision.motion;
  if (capture.velocityFresh) {
    inputs.decode = sparse
        ? policy::Decode{sparse->bias_x, sparse->bias_y, sparse->scale_x, sparse->scale_y, sparse->curve, 1u, sparse->flipped}
        : policy::DecodeOf({policy::Bias::eUnreal, policy::Units::eNdc, -1, 1}, capture.velocityWidth, capture.velocityHeight);
    inputs.fill = inputs.fillPicture = true;
  }
  inputs.gameCamera = capture.gameCameraKnown;
  inputs.layers = inputs.light = true;
  // The upstream stage keeps its first depth/luma pair even before a
  // camera fit. It skips missing depth and solves local motion on the GPU.
  inputs.movers = true;
  const auto width = capture.depth ? capture.depthWidth : current.width;
  const auto height = capture.depth ? capture.depthHeight : current.height;
  if (state.lens_fov > 0.f && width && height) {
    inputs.lensY = 1.f / std::tan(0.5f * state.lens_fov);
    inputs.lensX = inputs.lensY * static_cast<float>(height) / static_cast<float>(width);
  }
  if (follows && current.jitter && state.previous.jitter) {
    inputs.jitterStepX = (state.previous.u - current.u) * static_cast<float>(width);
    inputs.jitterStepY = (state.previous.v - current.v) * static_cast<float>(height);
  }
  feed::live::FeedFrame product;
  state.recorded = state.engine.Record(frame.commands, inputs, product);
  if (!state.recorded) return false;
  state.pending = current;
  state.pending_picture = nullptr;
  // As in live.cpp's shared feed, pictureMotion excludes warm-up and
  // unreadable images. Delayed camera/layer reports describe older frames.
  const bool layered = product.pictureMotion && !product.sceneDepth && state.layers;
  if ((product.sceneMotion || product.pictureMotion) && !frame.reset) {
    *output = {.motion = product.motion, .width = product.width, .height = product.height,
               .filled = product.sceneMotion, .fitted = product.pictureFit, .layered = layered};
    if (product.pictureMotion) state.pending_picture = product.motion;
  }
  return true;
}

bool SceneComposer::IsPictureInput(const FrameDx12& frame) const noexcept {
  // Vulkan can execute the capture list before guide normalization.
  return frame.native_motion && state_ && state_->pending_picture == frame.native_motion
      && state_->pending.generation == frame.source_generation && state_->pending.sequence == frame.source_sequence;
}

void SceneComposer::Submitted(ID3D12CommandQueue* queue) noexcept {
  if (!state_ || !state_->recorded || !queue) return;
  state_->engine.Submitted(queue);
  state_->previous = state_->pending;
  state_->recorded = false;
}

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
