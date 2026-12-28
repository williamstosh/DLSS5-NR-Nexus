/* Copyright (c) 2026 Michael Robles. SPDX-License-Identifier: MIT
 * Adapted from MFG-Unlocker tests/scene_feed/live_compose_warp_test.cpp.
 * Exercise the producer and its actual field contract on the Nexus test queue. */
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <DirectXPackedVector.h>
#include <cstdio>
#include <optional>
#include <string_view>

#include "d3d12_test_gpu.hpp"
#include "../scene_feed.hpp"
#include "../temporal/scene_composer_dx12.cpp"

namespace {

namespace backend = renodx::addons::dlss5::temporal_backend;
namespace discovery = renodx::addons::dlss5::scene_feed;
using d3d12_test::Check;
using d3d12_test::Gpu;
using d3d12_test::TextureTransfer;

constexpr UINT kWidth = 512, kHeight = 384;
constexpr int kMoveX = 6, kMoveY = -4;
constexpr int kMoves[] = {0, 4, 12};
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

uint8_t Shade(int x, int y) noexcept {
  const uint32_t column = uint32_t(x + (1 << 20)) / 10, row = uint32_t(y + (1 << 20)) / 10;
  uint32_t hash = (column * 0x9E3779B1u) ^ (row * 0x85EBCA77u);
  hash ^= hash >> 15;
  hash *= 0x2C1B3C6Du;
  hash ^= hash >> 12;
  hash *= 0x297A2D39u;
  hash ^= hash >> 15;
  return uint8_t(24u + hash % 208u);
}

uint16_t UnrealStored(float ndc) noexcept {
  return uint16_t(32767 + std::lround(ndc * (0.499f * 0.5f) * 65535.0f));
}

template <typename T>
void Upload(Gpu& gpu, ID3D12Resource* image, TextureTransfer& transfer, const std::vector<T>& pixels) {
  gpu.Transition(image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.UploadTexture(image, transfer, reinterpret_cast<const uint8_t*>(pixels.data()), pixels.size() * sizeof(T), kWidth * sizeof(T));
  gpu.Transition(image, D3D12_RESOURCE_STATE_COPY_DEST, kRead);
}

void CheckMotion(const std::vector<uint8_t>& values, UINT x, UINT y, float vx, float vy) {
  using namespace DirectX::PackedVector;
  HALF pair[2]{};
  std::memcpy(pair, values.data() + (y * kWidth + x) * sizeof(pair), sizeof(pair));
  const float dx = XMConvertHalfToFloat(pair[0]), dy = XMConvertHalfToFloat(pair[1]);
  if (!(std::abs(dx - vx) < 0.1f && std::abs(dy - vy) < 0.1f)) {
    std::fprintf(stderr, "motion %u,%u actual %.4f,%.4f expected %.4f,%.4f\n", x, y, dx, dy, vx, vy);
    throw std::runtime_error("wrong current-to-previous motion");
  }
}

// MFG Unlocker's LensFit and TestGameLens, reduced to one translated
// view and a yaw sequence. Exercise the actual FG projection and pose.
void GeneratorCamera() {
  namespace policy = ::scene_feed::live_policy;
  using Source = backend::GeneratorCameraSourceDx12;
  policy::Settings settings;
  backend::dx12::Picture image{.discovery = 7, .generation = 12, .sequence = 3, .width = kWidth, .height = kHeight};
  constexpr float fx = 1.5f, fy = 2.f;
  ::scene_feed::live::FeedFrame frame;
  frame.cameraKnown = true;
  frame.reversed = frame.reversedKnown = true;
  frame.camera[0] = frame.camera[5] = 1.f;
  frame.camera[2] = .5f * fx;
  backend::dx12::GeneratorCamera track;
  const auto current = track.Resolve(frame, image, settings, true, false, fy, 0.f);
  Check(current.matrix == Source::GAME && current.lens == Source::GAME && current.pose && !current.age
            && std::abs(current.view[12] + .05f) < 1.e-5f && current.clip_to_previous[8] == .5f * fx
            && std::abs(current.Focal() - fy) < 1.e-5f, "game camera to row-vector view, clip and lens");
  frame.reversed = false;
  Check(policy::MirrorCameraDepth(frame.camera, frame.camera), "express test fit in forward Z");
  frame.cameraAge = 2;
  auto previous = track.Resolve(frame, image, settings, false, false, fy, 0.f);
  Check(previous.matrix == Source::FIT && previous.age == 2 && previous.clip_to_previous == current.clip_to_previous
            && std::abs(previous.view[12] + .10f) < 1.e-5f, "forward Z fit was not normalized or lost its age");
  Check(!track.Resolve(frame, image, settings, false, true, 0.f, 0.f).Available(),
        "flat content must not accumulate a scrolling camera");
  frame.reversed = true;
  for (unsigned i = 0; i < policy::kLensMinSamples; ++i) {
    const double turn = .012 + .001 * i;
    frame.camera[2] = 0.f;
    frame.camera[3] = static_cast<float>(std::tan(turn) * fx);
    frame.camera[5] = static_cast<float>(1. / std::cos(turn));
    frame.camera[8] = static_cast<float>(-std::tan(turn) / fx);
    previous = track.Resolve(frame, image, settings, false, false, 0.f, 0.f);
    if (i == 0) {
      const auto duplicate = track.Resolve(frame, image, settings, false, false, 0.f, 0.f);
      Check(track.lens.Total() == 1 && duplicate.pose, "held fits add only one lens observation");
    }
  }
  Check(previous.lens == Source::FIT && previous.pose && std::abs(previous.Focal() - fy) < 1.e-5f
            && previous.Focal(1.4f) == 1.4f && std::abs(previous.view[2]) > .05f, "fit turns calibrate the automatic lens");
  settings.generatorCamera = false;
  const auto off = track.Resolve(frame, image, settings, false, false, 1.8f, 0.f);
  Check(off.matrix == Source::NONE && !off.pose && off.lens == Source::GAME, "camera and lens are independent");
}

void Scheduling() {
  namespace policy = ::scene_feed::live_policy;
  using Inputs = ::scene_feed::compose::Inputs;
  policy::Settings defaults;
  ::scene_feed::compose::Composer engine;
  backend::dx12::CompositionSchedule state;
  backend::dx12::Picture image{.width = kWidth, .height = kHeight};
  ::scene_feed::live::SceneCapture capture;
  capture.depthWidth = kWidth;
  capture.depthHeight = kHeight;
  capture.reversedKnown = capture.reversed = true;
  const auto schedule = [&](bool present, uint64_t key = 5, bool ortho = false) {
    capture.depthFresh = present;
    capture.depthKey = present ? key : 0;
    ++image.sequence;
    Inputs inputs;
    state.Prepare(engine, capture, {capture.depthKey, 0.f, ortho}, defaults, image, DXGI_FORMAT_R8G8B8A8_UNORM,
                  false, inputs);
    return inputs;
  };
  auto plan = schedule(true);
  Check(!plan.layers && plan.orient && plan.movers, "upstream picture defaults and depth sampling");
  plan = schedule(false);
  Check(plan.depthMissed, "single depth miss keeps luma but cannot publish an old fit");
  Check(!schedule(true).depthMissed, "the returning depth solves against the picture kept during the miss");
  Check(schedule(false).depthMissed && !schedule(false).depthMissed, "second depth miss forgets the old fit");
  plan = schedule(true);
  for (uint32_t i = 0; i < policy::kFlatDepthFrames; ++i) state.contents.Add(5, 128, 0);
  capture.gameCameraKnown = true;
  plan = schedule(true);
  Check(plan.orient && plan.depthEmpty && !plan.gameCamera && !plan.movers && !plan.layers
      && plan.motion == policy::MotionSource::eZero, "confirmed empty depth stops only the scene fit and keeps measuring");
  defaults.pictureLayers = true;
  plan = schedule(true);
  Check(plan.layers && plan.depthEmpty && !plan.movers && !plan.gameCamera && plan.motion == policy::MotionSource::ePicture,
        "opt-in permits layer voting on a flat scene without turning on 3D movers");
  capture.velocityFresh = true;
  Check(schedule(true).motion == policy::MotionSource::eVelocity, "empty observed D cannot cancel a game vector");
  defaults.pictureLayers = false;
  plan = schedule(true, 0, true);
  Check(!plan.depthEmpty && !plan.orient && plan.gameCamera && plan.motion == policy::MotionSource::eVelocity,
        "supplied depth and M do not inherit a flat observation");
  plan = schedule(true, 6);
  // FlatPicture remembers the picture across target rotations, while
  // DepthContents starts measuring the new target independently.
  Check(!state.contents.Empty(6) && plan.orient && plan.motion == policy::MotionSource::eVelocity,
        "new targets relearn contents without pausing game motion");
  for (uint32_t i = 0; i < policy::kFlatDepthFrames; ++i) state.contents.Add(6, 128, 128);
  plan = schedule(true, 6);
  Check(!plan.depthEmpty && !plan.orient && plan.movers, "a real scene ends content learning");

  state = {};
  for (uint32_t i = 0; i < 60; ++i) plan = schedule(true);
  Check(plan.worldNear && plan.cameraMotion == policy::CameraMotion::eJudged, "game camera auto policy and WorldNear");
  ::scene_feed::compose::FillReport bad;
  bad.game = bad.frames = bad.judged = policy::CameraTrust::kVotes;
  bad.texels = bad.off = 30000;
  state.TrustCamera(bad, image.sequence);
  plan = schedule(true);
  Check(!plan.gameCamera && !plan.worldNear && plan.motion == policy::MotionSource::eVelocity
      && plan.cameraMotion == policy::CameraMotion::eGame, "a conflicting camera rests without hiding M");
  image.sequence = state.camera.restUntil - 1;
  Check(schedule(true).gameCamera, "the camera returns on the upstream clock");
  Check(!schedule(true, 7, true).movers, "orthographic picture without measured scene");
  backend::CompositionSourceDx12 source{.vertical_focal = 1.5f, .lens = {1.f, 2.f, true, {0.1f, 0.2f, 0.3f}}};
  const auto n = image.sequence;
  Inputs turn, retained, expired;
  state.PickLens(source, n, kWidth, kHeight, turn);
  source.lens = {};
  state.PickLens(source, n + 1, kWidth, kHeight, retained);
  state.PickLens(source, n + 121, kWidth, kHeight, expired);
  Check(turn.turnKnown && turn.turn[2] == 0.3f && turn.lensX == 1.f && !retained.turnKnown
      && retained.lensY == 2.f && expired.lensY == 1.5f, "game turn is per-frame, game lens precedes Unity while recent");
}

// Both client paths below call the same producer as the ABI 4 exports.
// Only the new entry can pass a user preference between the two modules.
struct Dispatch {
  backend::dx12::SceneComposer* composer;
  ID3D12Device* device;
  unsigned legacy = 0, extended = 0;
  uint32_t flags = 0;

  backend::RecordSceneComposeDx12Fn record_scene_compose = +[](void* owner, const backend::FrameDx12* input,
      const backend::SceneMotionDx12* scene, uint64_t generation, backend::SceneCompositionDx12* output,
      const backend::SparseMotionDx12* sparse, backend::CompositionSourceDx12 source) noexcept {
    auto& call = *static_cast<Dispatch*>(owner);
    ++call.legacy;
    return call.composer->Record(call.device, *input, scene, generation, output, sparse, source);
  };

  backend::RecordSceneComposeOptionsDx12Fn record_scene_compose_options = +[](void* owner, const backend::FrameDx12* input,
      const backend::SceneMotionDx12* scene, uint64_t generation, backend::SceneCompositionDx12* output,
      const backend::SparseMotionDx12* sparse, backend::CompositionSourceDx12 source, uint32_t flags) noexcept {
    auto& call = *static_cast<Dispatch*>(owner);
    ++call.extended;
    call.flags = flags;
    return call.composer->Record(call.device, *input, scene, generation, output, sparse, source, nullptr, flags);
  };
};

void Compose(bool hardware) {
  Gpu gpu(hardware);
  backend::dx12::SceneComposer producer;
  Check(!discovery::PictureLayers(), "PictureLayers starts disabled");
  Dispatch dispatch{&producer, gpu.device.Get()};
  auto image = gpu.Texture(kWidth, kHeight);
  auto depth = gpu.Texture(kWidth, kHeight, DXGI_FORMAT_R16_FLOAT);
  auto velocity = gpu.Texture(kWidth, kHeight, DXGI_FORMAT_R16G16_UNORM);
  auto color_transfer = gpu.CreateTextureTransfer(image.Get());
  auto depth_transfer = gpu.CreateTextureTransfer(depth.Get());
  auto velocity_transfer = gpu.CreateTextureTransfer(velocity.Get());
  std::vector<uint32_t> color(kWidth * kHeight);
  std::vector<uint16_t> z(color.size());
  std::vector<uint32_t> vectors(color.size());
  for (UINT y = 0; y < kHeight; ++y) {
    for (UINT x = 0; x < kWidth; ++x) {
      z[y * kWidth + x] = DirectX::PackedVector::XMConvertFloatToHalf(
          0.25f + 0.5f * float((x * 7u + y * 13u) % 1024u) / 1024.f);
      // Half-width marked vectors. A static object and a moving patch
      // report the same zero. Only the second disagrees with the image.
      if (x >= 116 && x < 140 && y < 224) {
        vectors[y * kWidth + x] = 0x7FFF7FFFu;
      } else if (x >= kWidth / 8 && x < kWidth / 2) {
        vectors[y * kWidth + x] = UnrealStored(kMoveX / (0.5f * kWidth))
            | (uint32_t(UnrealStored(-kMoveY / (0.5f * kHeight))) << 16);
      }
    }
  }
  Upload(gpu, depth.Get(), depth_transfer, z);
  Upload(gpu, velocity.Get(), velocity_transfer, vectors);

  backend::SceneMotionDx12 scene{
      .camera = {1.f, 0.f, 0.f, -2.f * kMoveX / kWidth, 0.f, 1.f, 0.f, 2.f * kMoveY / kHeight, 0.f, 0.f, 0.f},
      .velocity_format = DXGI_FORMAT_R16G16_UNORM};
  uint64_t sequence = 0;
  const auto record = [&](int step, bool bands, uint64_t generation, bool reset, bool sparse, bool verify,
                          bool with_depth = false, bool audited = false, std::optional<bool> reversed = true) {
    for (UINT y = 0; y < kHeight; ++y) {
      for (UINT x = 0; x < kWidth; ++x) {
        const bool stationary = (with_depth || sparse) && x >= 232 && x < 280 && y >= 160 && y < 224;
        const int dx = bands ? kMoves[y / (kHeight / 3)] : stationary ? 0 : kMoveX;
        const int dy = bands || stationary ? 0 : kMoveY;
        color[y * kWidth + x] = 0xFF000000u | (uint32_t(Shade(int(x) - dx * step, int(y) - dy * step)) * 0x010101u);
      }
    }
    Upload(gpu, image.Get(), color_transfer, color);
    backend::FrameDx12 frame{.commands = gpu.list.Get(), .color = image.Get(), .color_state = kRead,
        .source_generation = 1, .source_sequence = ++sequence, .reset = reset,
        .native_motion = sparse ? velocity.Get() : nullptr, .native_depth = sparse || with_depth ? depth.Get() : nullptr,
        .motion_view_scale_x = sparse ? 0.5f : 1.f};
    frame.native_depth_inverted = reversed.value_or(false);
    backend::SceneCompositionDx12 result;
    if (sparse) {
      Check(!producer.Record(gpu.device.Get(), frame, nullptr, generation, &result) && !result.Bind(frame),
            "ordinary native motion must bypass composition");
    }
    const auto reading = ::scene_feed::live_policy::DecodeOf(
        {::scene_feed::live_policy::Bias::eUnreal, ::scene_feed::live_policy::Units::eNdc, -1, 1}, kWidth / 2, kHeight);
    const backend::SparseMotionDx12 packed{velocity.Get(), scene.velocity_format, kWidth / 2, kHeight,
        reading.biasX, reading.biasY, reading.scaleX, reading.scaleY, reading.curve, reading.flipped};
    if (audited) {
      auto missing_depth = frame;
      missing_depth.native_depth = nullptr;
      Check(!producer.Record(gpu.device.Get(), missing_depth, nullptr, generation, &result, &packed)
          && !result.Bind(missing_depth) && missing_depth.native_motion == frame.native_motion, "keep sparse M without depth");
    }
    const bool legacy = generation == 1 && step == 2;
    const bool enabled = legacy || bands || with_depth || sparse;
    const uint32_t source_flags = reversed ? 0u : backend::SCENE_COMPOSE_DEPTH_DIRECTION_UNKNOWN;
    if (source_flags) {
      const auto raw = backend::dx12::Capture(frame, nullptr, nullptr, source_flags);
      const auto known = backend::dx12::Capture(frame, nullptr, nullptr);
      Check(raw.depthFresh && raw.depth == depth.Get() && !raw.reversedKnown
                && raw.reversed == frame.native_depth_inverted && known.reversedKnown,
            "keep raw D and its sampling hint without inventing the convention");
    }
    discovery::picture_layers.store(enabled);
    auto api = dispatch;
    if (legacy) api.record_scene_compose_options = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto requests = discovery::refinements.picture_requests.load();
    const auto bindings = discovery::refinements.layered_bindings.load();
#endif
    const auto before = dispatch.extended;
    Check(discovery::RecordSceneComposition(api, &dispatch, &frame, sparse && !audited ? &scene : nullptr, generation,
              &result, audited ? &packed : nullptr, {with_depth || sparse ? 73u : 0u}, source_flags), "record composition");
    const auto expected = source_flags | (enabled ? backend::SCENE_COMPOSE_PICTURE_LAYERS : 0u);
    Check(legacy ? dispatch.extended == before && dispatch.legacy == 1
                 : dispatch.extended == before + 1 && dispatch.flags == expected,
          "client honors the selected entry and sends the current preference");
    if (!bands) Check(!result.layered, "disabled layers and real depth or M never claim the layered result");
    const bool bound = result.Bind(frame);
#if defined(NR_NEXUS_DEV_CONTROL)
    discovery::refinements.Bound(bound, result);
    Check(discovery::refinements.picture_requests.load() == requests + (enabled && !legacy)
              && discovery::refinements.layered_bindings.load() == bindings + (bound && result.layered),
          "count layer requests separately from bindings");
#endif
    if (step == 0) Check(!bound, "stale picture history");
    if (!sparse && (step == 1 || (step && with_depth))) {
      Check(bound && frame.native_depth == (with_depth ? depth.Get() : nullptr), "first picture pair precedes any CPU fit");
    }
    TextureTransfer readback{};
    if (verify) {
      Check(bound && frame.native_motion == result.motion && frame.native_depth == (sparse ? depth.Get() : nullptr),
            "motion and depth ownership");
      Check(result.width == kWidth && result.height == kHeight && !frame.motion_includes_jitter
          && frame.motion_to_uv_x == 1.f / kWidth && frame.motion_to_uv_y == 1.f / kHeight, "motion view mapping");
      Check(sparse ? result.with_vectors && !result.decoded_only : (bands ? result.layered : result.fitted), "picture, layer or fill delivery");
      readback = gpu.CreateTextureTransfer(result.motion);
      gpu.Transition(result.motion, kRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(result.motion, readback);
      gpu.Transition(result.motion, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
    }
    gpu.Transition(image.Get(), kRead, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    backend::SceneGeneratorCameraDx12 delivered;
    Check(!producer.ReadGeneratorCamera(frame.source_generation, sequence, &delivered), "unsubmitted camera");
    producer.Submitted(gpu.queue.Get());
    if (verify && !bands && (!sparse || !audited)) {
      const auto origin = sparse ? backend::GeneratorCameraSourceDx12::GAME : backend::GeneratorCameraSourceDx12::FIT;
      Check(producer.ReadGeneratorCamera(frame.source_generation, sequence, &delivered)
                && delivered.discovery_generation == generation && delivered.matrix == origin
                && (sparse ? delivered.age == 0 : delivered.age > 0), "actual composer camera and age");
      Check(!producer.ReadGeneratorCamera(frame.source_generation, sequence + 1, &delivered)
                && !producer.ReadGeneratorCamera(frame.source_generation + 1, sequence, &delivered),
            "camera crossed base frames or epochs");
    }
    if (verify) {
      Check(producer.IsPictureInput(frame) == !sparse, "motion ownership across capture and guide lists");
      ++frame.source_sequence;
      Check(!producer.IsPictureInput(frame), "a previous picture cannot change the next frame's normalization");
    }
    gpu.Submit();  // Include the composer's marker in the fixture's completion.
    if (verify) {
      const auto bytes = gpu.ReadTexture(readback);
      for (UINT y : {64u, 192u, 320u}) {
        for (UINT x : {64u, 256u, 448u}) {
          if (sparse && x == kWidth / 2 && (y == 192 || (audited && y == 64))) CheckMotion(bytes, x, y, 0.f, 0.f);
          else CheckMotion(bytes, x, y, bands ? -float(kMoves[y / (kHeight / 3)]) : -float(kMoveX), bands ? 0.f : -float(kMoveY));
        }
      }
    }
  };
  for (int step = 0; step < 4; ++step) record(step, false, 1, step == 0, false, step == 3);
  for (int step = 0; step < 4; ++step) record(step, true, 2, false, false, step == 3);
  record(4, false, 2, false, false, false);  // Disable in place, without a generation or source reset.

  // A current R8 audit is usable independently of D. The picture solve
  // supplies holes, while game and reconstructed pixels retain their UVs.
  auto decoded = gpu.Texture(kWidth, kHeight, DXGI_FORMAT_R16G16_FLOAT);
  auto coverage = gpu.Texture(kWidth, kHeight, DXGI_FORMAT_R8_UINT);
  auto decoded_transfer = gpu.CreateTextureTransfer(decoded.Get());
  auto coverage_transfer = gpu.CreateTextureTransfer(coverage.Get());
  const uint32_t covered_uv = DirectX::PackedVector::XMConvertFloatToHalf(1.f / 8.f);
  std::vector<uint32_t> current_uv(color.size());
  std::vector<uint8_t> covered(color.size());
  for (UINT y = 0; y < kHeight; ++y) {
    for (UINT x = 0; x < kWidth / 2; ++x) {
      covered[y * kWidth + x] = x < kWidth / 4 ? 2 : 1;
      current_uv[y * kWidth + x] = x < kWidth / 4 ? covered_uv : 0;
    }
  }
  Upload(gpu, decoded.Get(), decoded_transfer, current_uv);
  Upload(gpu, coverage.Get(), coverage_transfer, covered);
  const backend::SparseMotionDx12 masked{.packed = coverage.Get(), .format = DXGI_FORMAT_R8_UINT,
      .width = kWidth, .height = kHeight, .empty = backend::SparseMotionDx12::Empty::COVERAGE_R8};
  backend::dx12::SceneComposer mixed;
  const auto masked_picture = [&](int step, bool reset, bool enabled) {
    for (UINT y = 0; y < kHeight; ++y) {
      for (UINT x = 0; x < kWidth; ++x) {
        color[y * kWidth + x] = 0xFF000000u
            | (uint32_t(Shade(int(x) - kMoves[y / (kHeight / 3)] * step, int(y))) * 0x010101u);
      }
    }
    Upload(gpu, image.Get(), color_transfer, color);
    backend::FrameDx12 input{.commands = gpu.list.Get(), .color = image.Get(), .color_state = kRead,
        .source_generation = 1, .source_sequence = ++sequence, .reset = reset, .native_motion = decoded.Get()};
    backend::SceneCompositionDx12 result;
    const auto flags = enabled ? backend::SCENE_COMPOSE_PICTURE_LAYERS : 0u;
    const bool recorded = mixed.Record(gpu.device.Get(), input, nullptr, 7, &result, &masked, {}, nullptr, flags);
    Check(recorded == enabled, "no-depth layered request reaches the upstream picture-only route");
    const bool bound = recorded && result.Bind(input);
    Check(!input.native_depth && bound == (enabled && !reset && step > 0), "preserve independent D and picture history");
    const auto receipt = mixed.TakeVelocity(input);
    Check(receipt.original == decoded.Get() && receipt.coverage == coverage.Get()
              && receipt.width == kWidth && receipt.height == kHeight
              && receipt.composed == (bound ? result.motion : nullptr),
          "masked normalization retains the original UV and coverage alongside the picture fill");
    Check(!mixed.IsPictureInput(input), "a hybrid masked field must not be classified as pure picture motion");
    TextureTransfer holes{};
    if (step == 3 && enabled) {
      Check(bound && result.with_vectors && !result.decoded_only && result.layered && result.width == kWidth
                && result.height == kHeight && input.motion_to_uv_x == 1.f / kWidth,
            "actual picture layers bind as hole fill, not as a replacement for audited M");
      holes = gpu.CreateTextureTransfer(result.motion);
      gpu.Transition(result.motion, kRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(result.motion, holes);
      gpu.Transition(result.motion, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
      gpu.Transition(decoded.Get(), kRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(decoded.Get(), decoded_transfer);
      gpu.Transition(decoded.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
      gpu.Transition(coverage.Get(), kRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(coverage.Get(), coverage_transfer);
      gpu.Transition(coverage.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
    }
    gpu.Transition(image.Get(), kRead, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    if (recorded) {
      mixed.Submitted(gpu.queue.Get());
      gpu.Submit();
    }
    if (step == 3 && enabled) {
      const auto picture_pixels = gpu.ReadTexture(holes);
      for (const UINT y : {64u, 192u, 320u}) {
        CheckMotion(picture_pixels, 448, y, -float(kMoves[y / (kHeight / 3)]), 0.f);
      }
      const auto raw_pixels = gpu.ReadTexture(decoded_transfer);
      Check(raw_pixels.size() == current_uv.size() * sizeof(uint32_t)
                && !std::memcmp(raw_pixels.data(), current_uv.data(), raw_pixels.size()),
            "native stationary and moving UVs are unmodified even when the picture disagrees");
      Check(gpu.ReadTexture(coverage_transfer) == covered, "the same real R8 remains available for mode 5");
    }
  };
  for (int step = 0; step < 4; ++step) masked_picture(step, step == 0, true);
  masked_picture(4, false, false);
  masked_picture(0, true, true);

  record(0, false, 2, true, false, false, true);
  record(1, false, 2, false, false, false, true);
  record(2, false, 2, false, true, true);
  record(3, false, 2, false, true, true, true, true);

  // A motion target with no X sentinel can carry a real vertical vector.
  // Preserve it through composition while the game camera fills an empty pair.
  auto vertical = gpu.Texture(kWidth, kHeight, DXGI_FORMAT_R16G16_FLOAT);
  auto upload = gpu.CreateTextureTransfer(vertical.Get());
  std::fill(vectors.begin(), vectors.end(), 0u);
  const auto value = uint32_t(DirectX::PackedVector::XMConvertFloatToHalf(4.f / kHeight)) << 16;
  for (UINT row = 0; row < kHeight; ++row) std::fill_n(&vectors[row * kWidth + 64], 96, value);
  Upload(gpu, vertical.Get(), upload, vectors);
  for (UINT y = 0; y < kHeight; ++y) {
    for (UINT x = 0; x < kWidth; ++x) {
      const int moved = (x >= 64 && x < 160 ? 3 : 4) * kMoveX;
      color[y * kWidth + x] = 0xFF000000u | (uint32_t(Shade(int(x) - moved, int(y) - kMoveY * 4)) * 0x010101u);
    }
  }
  Upload(gpu, image.Get(), color_transfer, color);
  backend::FrameDx12 vertical_input{.commands = gpu.list.Get(), .color = image.Get(), .color_state = kRead,
      .source_generation = 1, .source_sequence = ++sequence, .native_motion = vertical.Get(), .native_depth = depth.Get()};
  const backend::SparseMotionDx12 measured{vertical.Get(), DXGI_FORMAT_R16G16_FLOAT, kWidth, kHeight,
      0.f, 0.f, float(kWidth), float(kHeight), 0, 0, backend::SparseMotionDx12::Empty::XY_ZERO};
  backend::SceneCompositionDx12 output;
  Check(producer.Record(gpu.device.Get(), vertical_input, &scene, 2, &output, &measured, {73})
            && output.Bind(vertical_input) && output.with_vectors && !output.decoded_only
            && vertical_input.native_depth == depth.Get(),
        "sparse output with game camera and independent depth");
  auto read = gpu.CreateTextureTransfer(vertical_input.native_motion);
  gpu.Transition(vertical_input.native_motion, kRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(vertical_input.native_motion, read);
  gpu.Transition(vertical_input.native_motion, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead);
  gpu.Transition(image.Get(), kRead, D3D12_RESOURCE_STATE_COMMON);
  gpu.Submit();
  producer.Submitted(gpu.queue.Get());
  gpu.Submit();
  const auto pixels = gpu.ReadTexture(read);
  CheckMotion(pixels, 96, 64, 0.f, 4.f);
  CheckMotion(pixels, 448, 64, -float(kMoveX), -float(kMoveY));

  // A missing clear in the middle of a continuous raw D sequence does
  // not invalidate the luma pair or the independently bound depth.
  const std::optional<bool> direction[] = {false, std::nullopt, std::nullopt, false};
  for (int step = 0; step < 4; ++step) record(step, false, 3, step == 0, false, false, true, false, direction[step]);
  discovery::picture_layers.store(false);
  // Feed the composer's own delayed depth sums back into FlatPicture.
  // A cleared game target is measured even while its camera rests.
  using ::scene_feed::live_policy::kFlatDepthFrames;
  auto empty = gpu.Texture(kWidth, kHeight, DXGI_FORMAT_R16_FLOAT);
  auto cleared = gpu.CreateTextureTransfer(empty.Get());
  Upload(gpu, empty.Get(), cleared, std::vector<uint16_t>(z.size()));
  gpu.Transition(image.Get(), D3D12_RESOURCE_STATE_COMMON, kRead);
  const auto observed = [&](ID3D12Resource* plane, uint64_t key, bool reset = false, bool packed = false) {
    backend::FrameDx12 input{.commands = gpu.list.Get(), .color = image.Get(), .color_state = kRead,
        .source_generation = 2, .source_sequence = ++sequence, .reset = reset, .native_depth = plane};
    backend::SceneCompositionDx12 result{};
    if (packed) {
      input.native_motion = velocity.Get();
      input.motion_view_scale_x = 0.5f;
    }
    Check(producer.Record(gpu.device.Get(), input, &scene, 3, &result, nullptr, {key}), "record depth observation");
    if (packed) {
      Check(result.decoded_only && result.with_vectors && result.Bind(input) && input.native_motion == result.motion,
            "a flat observed D keeps the decoded velocity without claiming a camera fill");
    }
    gpu.Submit();
    producer.Submitted(gpu.queue.Get());
    gpu.Submit();
    Check(input.native_depth == plane, "reconstruction cannot replace selected depth");
    return result;
  };
  for (uint32_t i = 0; i < kFlatDepthFrames; ++i) {
    Check(!observed(empty.Get(), 91, !i).camera_resting, "pending depth samples are not evidence of an empty target");
  }
  const auto resting = observed(empty.Get(), 91);
  Check(resting.camera_resting && !resting.motion, "flat picture ignores a stationary depth camera");
  observed(empty.Get(), 91, false, true);
  observed(depth.Get(), 91);
  Check(observed(depth.Get(), 91).motion, "real depth restores reconstruction from the same target");
  Check(observed(empty.Get(), 0).motion, "directly supplied depth stays out of flat target learning");
}

}  // namespace

int main(int argc, char** argv) try {
  const bool hardware = argc == 2 && std::string_view(argv[1]) == "--hardware";
  Check(argc == 1 || hardware, "Usage: fixture [--hardware]");
  GeneratorCamera();
  Scheduling();
  Compose(hardware);
  std::printf("PASS scene-composition-dx12 evidence=%s\n", hardware ? "NATIVE_GPU" : "WARP");
  std::puts("NR_RELEASE_PARITY scene-composition-dx12 motion picture=1 default_layers=0 opt_in_layers=3 sparse=1 native=1 reset=1 depth_resume=1");
#if defined(NR_NEXUS_DEV_CONTROL)
  std::puts("PASS scene-composition-dx12 dev=1");
#else
  std::puts("PASS scene-composition-dx12 dev=0");
#endif
  return 0;
} catch (const std::exception& error) {
  std::fprintf(stderr, "FAIL scene-composition-dx12: %s\n", error.what());
  return 1;
}
