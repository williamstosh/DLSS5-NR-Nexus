/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Scheduling adapted from MFG Unlocker v1.8.2, scene_feed/live.cpp.
// Copyright (c) 2026 Michael Robles. See third_party/mfg-unlocker/LICENSE.
#include "scene_composer_dx12.hpp"

// One translation unit gives each Nexus guide stream its own upstream
// Composer, without the singleton used by the upstream swap-chain host.
#include <scene_feed/live_compose.cpp>
#include <scene_feed/camera_matrix.h>

namespace renodx::addons::dlss5::temporal_backend::dx12 {
namespace {
namespace feed = ::scene_feed;
namespace policy = feed::live_policy;

struct Picture {
  uint64_t discovery = 0, generation = 0, sequence = 0;
  uint32_t left = 0, top = 0, width = 0, height = 0;
  bool jitter = false;
  float u = 0, v = 0;
  bool mirrored = false;

  bool Follows(const Picture& previous) const noexcept {
    return discovery == previous.discovery && generation == previous.generation && sequence == previous.sequence + 1
        && left == previous.left && top == previous.top && width == previous.width && height == previous.height
        && mirrored == previous.mirrored;
  }
};

bool Region(uint32_t size, float offset, float scale, uint32_t& first, uint32_t& count) noexcept {
  if (!std::isfinite(offset) || !std::isfinite(scale) || offset < 0.f || scale <= 0.f || offset > 1.f || scale > 1.f) return false;
  first = static_cast<uint32_t>(std::lround(static_cast<double>(size) * offset));
  count = static_cast<uint32_t>(std::lround(static_cast<double>(size) * scale));
  return count && count <= size - first;
}

feed::live::SceneCapture Capture(const FrameDx12& frame, const SceneMotionDx12* scene,
                                 const SparseMotionDx12* sparse, uint32_t flags = 0) noexcept {
  feed::live::SceneCapture capture;
  if (frame.native_depth) {
    const auto desc = frame.native_depth->GetDesc();
    capture.depthRead = NativeDepthSrvFormat(desc);
    if (capture.depthRead != DXGI_FORMAT_UNKNOWN
        && Region(static_cast<uint32_t>(desc.Width), frame.depth_view_offset_x, frame.depth_view_scale_x,
                  capture.depthLeft, capture.depthWidth)
        && Region(desc.Height, frame.depth_view_offset_y, std::abs(frame.depth_view_scale_y), capture.depthTop, capture.depthHeight)) {
      capture.depth = frame.native_depth;
      capture.depthFresh = true;
      capture.reversedKnown = !(flags & SCENE_COMPOSE_DEPTH_DIRECTION_UNKNOWN);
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

// Adapted from MFG Unlocker seat_dlssg.cpp SetConstants (Michael Robles,
// MIT). Nexus already has one Composer per source. Keep the lens and pose
// with that stream, independent of the FG model and the presentation API.
struct GeneratorCamera {
  policy::LensEstimate lens;
  policy::Pose pose;
  std::array<float, 11> last{};
  bool sampled = false, placed = false;

  SceneGeneratorCameraDx12 Resolve(const feed::live::FeedFrame& frame, const Picture& current,
      const policy::Settings& settings, bool game, bool flat, float focal, float estimate) noexcept {
    namespace matrix = feed::camera_matrix;
    using Source = GeneratorCameraSourceDx12;
    SceneGeneratorCameraDx12 out{.discovery_generation = current.discovery};
    if (flat) {
      *this = {};
      return out;
    }
    const float aspect = static_cast<float>(current.width) / static_cast<float>(current.height);
    const bool camera = settings.generatorCamera && frame.cameraKnown;
    // A readback can serve several source frames. Count a distinct turn
    // once for the lens; the pose still advances on each accepted base.
    if (camera && (!sampled || std::memcmp(last.data(), frame.camera, sizeof(frame.camera)) != 0)) {
      std::copy_n(frame.camera, last.size(), last.begin());
      sampled = true;
      lens.Add(policy::SampleLens(frame.camera, frame.reversed, aspect));
    }
    if (settings.generatorFov > 0.f) {
      out.vertical_fov = settings.generatorFov;
      out.lens = Source::CONFIGURED;
    } else if (settings.generatorFov < 0.f) {
      if (focal > 0.f && std::isfinite(focal)) {
        out.vertical_fov = 2.f * std::atan(1.f / focal);
        out.lens = Source::GAME;
      } else if (lens.Known() || estimate > 0.f) {
        out.vertical_fov = lens.Known() ? static_cast<float>(lens.FovY()) : estimate;
        out.lens = Source::FIT;
      }
    }

    // Composer returns the fit in original device Z. The normalized guide
    // and the SDK projection use near-one, including on forward-Z games.
    float fit[11]{}, inverse[16]{};
    if (camera && frame.reversed) std::copy_n(frame.camera, 11, fit);
    const bool normalized = camera && (frame.reversed || policy::MirrorCameraDepth(frame.camera, fit, game));
    if (normalized && matrix::FittedCamera(fit, true, false, out.clip_to_previous.data(), inverse)) {
      out.matrix = game ? Source::GAME : Source::FIT;
      out.age = frame.cameraAge;
      float projection[16]{};
      const float fov = out.vertical_fov > 0.f ? out.vertical_fov : matrix::kVerticalFov;
      double turn[3][3]{}, move[3]{};
      if (settings.generatorPose && matrix::Projection(aspect, fov, true, projection, inverse)
          && policy::CameraStep(fit, true, projection[0], projection[5], matrix::kNear, turn, move)) {
        // The seat skips just a spurious pose step, not its other inputs.
        constexpr double kMaxMove = 10.0 * matrix::kNear, kMaxTurn = .5;
        const double moved = std::sqrt(move[0] * move[0] + move[1] * move[1] + move[2] * move[2]);
        const double cosine = .5 * (turn[0][0] + turn[1][1] + turn[2][2] - 1.);
        if (moved <= kMaxMove && cosine >= std::cos(kMaxTurn)) {
          pose.Step(turn, move);
          placed = true;
        }
      }
    }
    // Pose is world-from-view with column vectors. The SDK takes the
    // inverse as a row-vector view. Translation is -position * rotation.
    if (placed && settings.generatorPose && settings.generatorCamera) {
      for (int j = 0; j < 3; ++j) {
        double offset = 0.;
        for (int i = 0; i < 3; ++i) {
          out.view[4 * i + j] = static_cast<float>(pose.r[i][j]);
          offset -= pose.p[i] * pose.r[i][j];
        }
        out.view[12 + j] = static_cast<float>(offset);
      }
      out.view[15] = 1.f;
      out.pose = true;
    }
    return out;
  }
};

// Keep the host decisions with their owning Composer. The imported
// policies only choose how to fill holes or reconstruct missing motion.
struct CompositionSchedule {
  uint64_t depth_key = 0;
  policy::DepthContents contents;
  policy::FlatPicture picture;
  policy::GeneratorDepth depth;
  bool through_miss = false;
  uint32_t sources = 0;
  policy::CameraTrust camera;
  uint64_t turned = 0, used = 0;
  policy::LensTrust lens;
  policy::LensSource lens_source = policy::LensSource::eNone;
  uint64_t lens_since = 0, game_lens_frame = 0;
  float game_x = 0.f, game_y = 0.f;
  float estimated_fov = 0.f;
  bool layers = false;
  GeneratorCamera generator;

  // CollectFill adds to its argument. A fresh report is the delta that
  // live.cpp obtains by subtracting two consecutive accumulated reports.
  void TrustCamera(const feed::compose::FillReport& batch, uint64_t number) noexcept {
    if (!batch.frames || batch.game != batch.frames) return;
    const bool turning = turned && number >= turned && number - turned <= policy::CameraTrust::kTurningFrames;
    const uint64_t vectored = batch.texels > batch.empty ? batch.texels - batch.empty : 0;
    camera.Add(number, batch.frames, batch.judged == batch.frames, batch.texels, vectored, batch.off, batch.backed,
               turning, {batch.judgePoints, batch.still, batch.moved});
  }

  void Collect(feed::compose::Composer& engine, uint64_t number) noexcept {
    if (depth_key) {
      policy::AuditPair pairs[16];
      const auto count = engine.Collect(pairs, static_cast<uint32_t>(std::size(pairs)));
      for (uint32_t i = 0; i < count; ++i) {
        const auto& pair = pairs[i];
        contents.Add(pair.depthKey, pair.depthPoints, pair.depthVaried);
      }
    }
    feed::compose::FillReport batch;
    if (!engine.CollectFill(batch)) return;
    layers = batch.layerTexels != 0;
    TrustCamera(batch, number);
    estimated_fov = batch.lensFov;
    // TrustLensLocked ignores reports still returning from the previous lens.
    constexpr uint64_t kLensReportFrames = 4;
    if (number >= lens_since + kLensReportFrames && lens.Add(lens_source, number, batch.met, batch.refused)
        && lens_source == policy::LensSource::eEstimate) {
      engine.ForgetLens();
      estimated_fov = 0.f;
    }
  }

  void PickLens(const CompositionSourceDx12& source, uint64_t number, uint32_t width, uint32_t height,
                feed::compose::Inputs& inputs) noexcept {
    using Lens = policy::LensSource;
    auto choice = Lens::eNone;
    constexpr uint64_t kGameLensFrames = 120;
    const bool read = camera.Trusted(number);
    if (read && source.lens.x > 0.f && source.lens.y > 0.f) {
      game_x = source.lens.x;
      game_y = source.lens.y;
      game_lens_frame = number;
    }
    const bool recent = read && game_lens_frame && number - game_lens_frame <= kGameLensFrames;
    if (recent && game_lens_frame == number && source.lens.turn_known && lens.Usable(Lens::eTurn, number)) {
      choice = Lens::eTurn;
      inputs.turnKnown = true;
      std::copy_n(source.lens.turn, 3, inputs.turn);
    } else if (recent && lens.Usable(Lens::eGame, number)) {
      choice = Lens::eGame;
    } else if (source.vertical_focal > 0.f && !source.orthographic && lens.Usable(Lens::eUnity, number)) {
      choice = Lens::eUnity;
      inputs.lensY = source.vertical_focal;
    } else if (estimated_fov > 0.f && lens.Usable(Lens::eEstimate, number)) {
      choice = Lens::eEstimate;
      inputs.lensY = 1.f / std::tan(0.5f * estimated_fov);
    }
    if (choice == Lens::eTurn || choice == Lens::eGame) {
      inputs.lensX = game_x;
      inputs.lensY = game_y;
    } else if (choice != Lens::eNone) {
      inputs.lensX = inputs.lensY * static_cast<float>(height) / static_cast<float>(width);
    }
    if (choice != lens_source) {
      lens_source = choice;
      lens_since = number;
    }
  }

  // The upstream orientation pass also measures depth contents. Keep
  // measuring a blank target until a real scene replaces the blank.
  bool Flat(const feed::live::SceneCapture& capture, const CompositionSourceDx12& source,
            feed::compose::Inputs& inputs) noexcept {
    const bool found = capture.depthFresh && capture.depthKey;
    const bool perspective = !source.orthographic && source.vertical_focal > 0.f;
    const auto key = capture.depthKey;
    const bool flat = picture.Update(found, capture.reversedKnown, contents.Empty(key), contents.Full(key),
                                     source.orthographic, perspective, contents.Settled(key));
    const bool until_full = source.orthographic || (!perspective && !picture.Solid());
    inputs.orient = found && !(until_full ? contents.Full(key) : contents.Settled(key));
    inputs.depthEmpty = found && flat;
    return flat;
  }

  void TrackCamera(const feed::live::SceneCapture& capture, const policy::Settings& settings,
                   uint64_t number, bool flat, feed::compose::Inputs& inputs) noexcept {
    inputs.gameCamera = capture.gameCameraKnown && !flat && camera.Trusted(number);
    if (inputs.gameCamera) {
      ++used;
      if (policy::CameraTurnPixels(capture.gameCamera, capture.depthWidth, capture.depthHeight)
          >= policy::CameraTrust::kTurningPixels) turned = number;
    }
    inputs.cameraMotion = policy::CameraMotionFor(settings.cameraMotion, inputs.gameCamera);
    inputs.worldNear = policy::WorldNear(used, camera.distrusts);
  }

  void Prepare(feed::compose::Composer& engine, const feed::live::SceneCapture& capture,
               const CompositionSourceDx12& source, const policy::Settings& settings,
               const Picture& current, DXGI_FORMAT format, bool reset, feed::compose::Inputs& inputs) noexcept {
    const uint64_t number = current.sequence;
    const bool changed = capture.depthFresh && depth_key != capture.depthKey;
    if (changed) {
      depth_key = capture.depthKey;
      contents.Start(depth_key);
    }
    const bool supplied = capture.depthFresh && !capture.depthKey;
    const bool flat = !supplied && settings.depthContents && Flat(capture, source, inputs);
    const bool used_depth = capture.depthFresh && !inputs.depthEmpty;
    const auto decision = policy::Decide({.attached = true, .depth = used_depth, .candidate = capture.velocityFresh,
        .audit = capture.velocityFresh ? policy::AuditState::eProven : policy::AuditState::eLearning,
        .mode = settings.motion, .pictureOnly = settings.pictureOnly,
        .pictureCamera = settings.pictureCamera && (!flat || settings.pictureLayers)});
    // An observed empty D can remove the camera fill, never the game's
    // independently decoded M. Dense vectors bypass this path altogether.
    inputs.motion = capture.velocityFresh ? policy::MotionSource::eVelocity : decision.motion;
    inputs.fill = settings.cameraFill;
    inputs.fillPicture = settings.pictureCamera;
    inputs.light = settings.carriedLight;
    inputs.movers = settings.measuredMotion && !flat;
    inputs.layers = settings.pictureLayers;
    // Layer tiles live in the upstream solver's shared workspace. Disabling
    // them stops the optional layer passes and drops only their report.
    if (!inputs.layers) layers = false;
    const uint32_t width = used_depth ? capture.depthWidth : capture.velocityFresh ? capture.velocityWidth : current.width;
    const uint32_t height = used_depth ? capture.depthHeight : capture.velocityFresh ? capture.velocityHeight : current.height;

    // Adapt the depthmiss.1 recovery only to this fit's history. Never
    // hold a consumer or carry an image from the previous frame.
    policy::GeneratorDepth::Step step;
    if (supplied) {
      depth = {};
    } else {
      step = depth.Update(number, {width, height, current.left, current.top, format, false}, reset, used_depth,
                          {capture.reversedKnown, capture.reversed});
    }
    constexpr uint32_t kAttached = 0x40u, kSupplied = 0x100u;
    const uint32_t next = kAttached | (supplied ? kSupplied : 0u) | uint32_t(used_depth)
        | (static_cast<uint32_t>(inputs.motion) << 1);
    const bool handover = sources && ((sources ^ next) & ~(3u << 1)) == 0 && settings.pictureCamera && settings.cameraFill
        && policy::MotionHandover(static_cast<policy::MotionSource>((sources >> 1) & 3u), inputs.motion);
    const bool bridge = policy::CameraThroughMiss(step, sources, next, reset, changed);
    if (through_miss && !used_depth) engine.ForgetCamera();
    through_miss = inputs.depthMissed = bridge && !used_depth;
    // GeneratorDepth also holds an SDK context when a clear was not
    // observed. Only a conflicting, known convention invalidates this fit.
    if (bridge) engine.ResetHistory(false);
    else if ((sources && sources != next && !handover) || step.reset || (step.hold && capture.reversedKnown)) {
      engine.ResetHistory(true);
      generator = {};
    }
    sources = next;

    TrackCamera(capture, settings, number, flat, inputs);
    if (!flat && settings.cameraSolve && width && height) PickLens(source, number, width, height, inputs);
  }
};
}  // namespace

struct SceneComposer::State {
  feed::compose::Composer engine;
  Picture previous, pending;
  ID3D12Resource* pending_picture = nullptr;
  bool recorded = false;
  CompositionSchedule schedule;
  SceneGeneratorCameraDx12 generator_camera;

  ~State() { engine.Destroy(); }
};

bool SceneComposer::Record(ID3D12Device* device, const FrameDx12& frame, const SceneMotionDx12* scene,
                           uint64_t discovery_generation, SceneCompositionDx12* output, const SparseMotionDx12* sparse,
                           CompositionSourceDx12 source, const policy::Settings* options, uint32_t flags) noexcept {
  masked_ = {};
  if (!output) return false;
  *output = {};
  if (!device || !frame.color || !frame.commands || frame.media_body.sample || (frame.native_motion && !scene && !sparse)) return false;
  SparseMotionDx12 decoded;
  if (sparse && sparse->Masked()) {
    if (!frame.native_motion) return false;
    masked_ = {frame.native_motion, sparse->packed, sparse->width, sparse->height,
               frame.commands, frame.source_generation, frame.source_sequence};
    // The source already decoded to current-to-previous UV. Use it for
    // the upstream fit. Its zero-pair convention is only a proposal for
    // filling gaps: guide normalization keeps every covered original.
    decoded = {.packed = frame.native_motion, .format = DXGI_FORMAT_R16G16_FLOAT,
               .width = sparse->width, .height = sparse->height,
               .scale_x = static_cast<float>(sparse->width), .scale_y = static_cast<float>(sparse->height),
               .empty = SparseMotionDx12::Empty::XY_ZERO};
    sparse = &decoded;
  }
  static const policy::Settings defaults;
  static const policy::Settings with_layers{.pictureLayers = true};
  const auto& settings = options ? *options : (flags & SCENE_COMPOSE_PICTURE_LAYERS) ? with_layers : defaults;
  auto capture = Capture(frame, scene, sparse, flags);
  if (capture.depthFresh) capture.depthKey = source.observed_depth;
  // Only the already decoded, covered source can combine a picture-only
  // fit with real M without asking the upstream solver to invent scene depth.
  const bool masked_picture = masked_.coverage && !frame.native_depth && settings.pictureLayers;
  // Leave packed vectors and other unrepresentable views with their original reader.
  if ((scene || sparse) && !masked_picture && (!capture.depth || (frame.native_motion && !capture.velocity))) return false;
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
      frame.native_jitter_u, frame.native_jitter_v,
      capture.depth ? frame.depth_view_scale_y < 0.f : state.previous.mirrored};
  const bool follows = !frame.reset && !state.recorded && current.Follows(state.previous);
  if (!follows) {
    state.engine.ResetHistory(true);
    state.engine.ForgetLens();
    state.schedule = {};
  } else {
    state.schedule.Collect(state.engine, current.sequence);
  }
  feed::compose::Inputs inputs;
  inputs.scene = &capture;
  inputs.depthFlipped = capture.depth && current.mirrored;
  inputs.color = frame.color;
  inputs.colorState = frame.color_state;
  inputs.colorLeft = current.left;
  inputs.colorTop = current.top;
  inputs.colorWidth = current.width;
  inputs.colorHeight = current.height;
  if (inputs.depthFlipped && source.lens.turn_known) policy::MirrorCameraTurn(source.lens.turn);
  state.schedule.Prepare(state.engine, capture, source, settings, current, desc.Format,
                         frame.reset, inputs);
  if (capture.velocityFresh) {
    inputs.decode = sparse
        ? policy::Decode{sparse->bias_x, sparse->bias_y, sparse->scale_x, sparse->scale_y,
                         sparse->curve, sparse->empty == SparseMotionDx12::Empty::XY_ZERO ? 0u : 1u,
                         sparse->flipped}
        : policy::DecodeOf({policy::Bias::eUnreal, policy::Units::eNdc, -1, 1}, capture.velocityWidth, capture.velocityHeight);
  }
  const auto width = capture.depth && !inputs.depthEmpty ? capture.depthWidth : current.width;
  const auto height = capture.depth && !inputs.depthEmpty ? capture.depthHeight : current.height;
  if (follows && current.jitter && state.previous.jitter) {
    inputs.jitterStepX = (state.previous.u - current.u) * static_cast<float>(width);
    inputs.jitterStepY = (state.previous.v - current.v) * static_cast<float>(height);
  }
  feed::live::FeedFrame product;
  state.recorded = state.engine.Record(frame.commands, inputs, product);
  if (!state.recorded) return false;
  state.pending = current;
  const float focal = state.schedule.lens_source == policy::LensSource::eEstimate ? 0.f : inputs.lensY;
  // A reset can carry fresh intrinsics, never a step from the old view.
  if (!follows) product.cameraKnown = false;
  state.generator_camera = state.schedule.generator.Resolve(product, current, settings,
      inputs.gameCamera && !product.cameraAge, inputs.depthEmpty || source.orthographic,
      focal > 0.f ? focal : source.vertical_focal, state.schedule.estimated_fov);
  state.pending_picture = nullptr;
  // As in live.cpp's shared feed, pictureMotion excludes warm-up and
  // unreadable images. Delayed camera/layer reports describe older frames.
  const bool layered = inputs.layers && product.pictureMotion && !product.sceneDepth && state.schedule.layers;
  // sceneMotion says the game supplied vectors. cameraSolved reports
  // whether the GPU fill ran, independently of any delayed statistics.
  // A sparse audit already has a decoded texture in its original grid.
  const bool decoded_only = product.sceneMotion && !product.cameraSolved;
  const bool already_decoded = decoded_only && sparse && frame.native_motion;
  const bool picture_fill = masked_picture && product.pictureMotion;
  if ((product.sceneMotion || product.pictureMotion) && !frame.reset && !already_decoded) {
    *output = {.motion = product.motion, .width = product.width, .height = product.height,
               .with_vectors = product.sceneMotion || picture_fill, .fitted = product.pictureFit, .layered = layered,
               .decoded_only = decoded_only};
    // The guide recorder uses the original UV where R8 declares a sample
    // and this fit only for holes. It is not a replaceable pure-picture field.
    if (product.pictureMotion && !picture_fill) state.pending_picture = product.motion;
    if (masked_.coverage && (product.sceneMotion || picture_fill)) masked_.composed = product.motion;
  }
  output->camera_resting = capture.gameCameraKnown && !inputs.gameCamera;
  return true;
}

bool SceneComposer::IsPictureInput(const FrameDx12& frame) const noexcept {
  // Vulkan can execute the capture list before guide normalization.
  return frame.native_motion && state_ && state_->pending_picture == frame.native_motion
      && state_->pending.generation == frame.source_generation && state_->pending.sequence == frame.source_sequence;
}

bool SceneComposer::ReadGeneratorCamera(uint64_t generation, uint64_t sequence,
                                       SceneGeneratorCameraDx12* output) const noexcept {
  if (!state_ || !output || state_->recorded || state_->previous.generation != generation
      || state_->previous.sequence != sequence || !state_->generator_camera.Available()) return false;
  *output = state_->generator_camera;
  return true;
}

void SceneComposer::Submitted(ID3D12CommandQueue* queue) noexcept {
  if (!state_ || !state_->recorded || !queue) return;
  state_->engine.Submitted(queue);
  state_->previous = state_->pending;
  state_->recorded = false;
}

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
