/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef RESHADE_ADDON
#define RESHADE_ADDON 1
#endif

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>

#include "../bridge/scene_reprojection.hpp"
#include "../temporal/standalone_camera_events.hpp"
#include "../temporal/standalone_xefg_virtual_camera.hpp"

namespace {
namespace camera = renodx::addons::dlss5::temporal_backend::standalone_camera_source;
namespace db = renodx::addons::dlss5::scene_feed::database;
using camera::internal::ListKind;

using renodx::addons::dlss5::temporal_backend::standalone_xefg_camera::VirtualCamera;
static_assert(VirtualCamera::VIEW == std::array<float, 16>{1.f, 0.f, 0.f, 0.f,
                                                          0.f, 1.f, 0.f, 0.f,
                                                          0.f, 0.f, 1.f, 0.f,
                                                          0.f, 0.f, 0.f, 1.f});

constexpr camera::DeviceQueue SOURCE{.device = 10, .queue = 20};
constexpr camera::DeviceQueue OTHER_QUEUE{.device = 10, .queue = 21};
constexpr camera::Viewport MAIN_VIEW{.x = 16.f, .y = 8.f, .width = 1280.f, .height = 720.f};
constexpr camera::Viewport SHADOW_VIEW{.width = 1024.f, .height = 1024.f};
constexpr uint64_t MAIN_DSV = 42, MAIN_DEPTH = 43, SHADOW_DSV = 44, SHADOW_DEPTH = 45;
constexpr uint64_t ALT_DSV = 46, ALT_DEPTH = 47;
constexpr uint64_t VIEW_BUFFER = 50, PROJECTION_BUFFER = 51, LIST = 72, ROOT_LAYOUT = 90;
constexpr uint64_t OBJECT_BUFFER = 52;
constexpr std::array<float, 2> JITTER{0.0005f, -0.00125f};

int checks = 0, failures = 0;

void Check(bool ok, std::string_view name) {
  ++checks;
  if (!ok) {
    ++failures;
    std::cerr << "FAIL " << name << '\n';
  }
}

camera::Matrix View(float position) {
  return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -position, 0, 0, 1};
}

camera::Matrix Projection(bool reversed, bool right_handed, bool jittered) {
  const float sign = (right_handed ? -1.f : 1.f);
  const float a = (reversed ? 0.f : 100.f / 99.75f);
  const float b = (reversed ? 0.25f : -25.f / 99.75f);
  return {1.7f, 0, 0, 0, 0, 1.8f, 0, 0, (jittered ? JITTER[0] * sign : 0.f),
          (jittered ? JITTER[1] * sign : 0.f), a * sign, sign, 0, 0, b, 0};
}

std::array<camera::Sample, 48> Tracks(float from, float to, bool reversed, bool right_handed) {
  const auto p = Projection(reversed, right_handed, false);
  std::array<camera::Sample, 48> tracks;
  for (size_t i = 0; i < tracks.size(); ++i) {
    const float z = 2.f + (static_cast<float>(i % 5) * 0.9f);
    const float x = (static_cast<float>(i % 8) - 3.5f) * 0.09f * z;
    const float y = (static_cast<float>(i / 8) - 2.5f) * 0.11f * z;
    const float depth = (p[10] * p[11]) + (p[14] / z);
    const float v = 0.5f - (y * p[5] / z * 0.5f);
    tracks[i] = {.current_u = 0.5f + ((x - to) * p[0] / z * 0.5f), .current_v = v, .previous_u = 0.5f + ((x - from) * p[0] / z * 0.5f), .previous_v = v, .current_depth = depth, .previous_depth = depth, .confidence = 1.f, .visible = 1.f};
  }
  return tracks;
}

void TestExplicitViewHandedness() {
  using camera::internal::IsRigidView;
  constexpr auto allow_change = camera::internal::ViewHandedness::ALLOW_CHANGE;
  const auto world_to_view = [](float eye_x, float eye_z) -> camera::Matrix {
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, -eye_x, 0, eye_z, 1};
  };
  constexpr float previous_x = 1.f, previous_z = -1.f;
  constexpr float current_x = 1.25f, current_z = -0.5f;
  const auto previous_view = world_to_view(previous_x, previous_z);
  const auto current_view = world_to_view(current_x, current_z);
  Check(IsRigidView(View(current_x)) && IsRigidView(View(current_x), allow_change),
        "both rigid view checks accept a handedness-preserving transform");
  Check(!IsRigidView(current_view) && IsRigidView(current_view, allow_change),
        "only the explicit check accepts a right-handed world to left-handed view");

  auto scaled = current_view;
  scaled[10] = -1.1f;
  auto sheared = current_view;
  sheared[4] = 0.1f;
  auto projective = current_view;
  projective[3] = 0.1f;
  auto invalid_translation = current_view;
  invalid_translation[14] = std::numeric_limits<float>::quiet_NaN();
  Check(!IsRigidView(scaled, allow_change) && !IsRigidView(sheared, allow_change)
            && !IsRigidView(projective, allow_change) && !IsRigidView(invalid_translation, allow_change),
        "the explicit check still rejects scale, shear, projective terms and nonfinite translation");

  const auto matrix = Projection(true, false, false);
  const auto projection = camera::internal::ReadPerspectiveProjection(matrix);
  Check(projection && projection->forward_sign == 1.f, "left-handed projection uses positive view Z");
  if (!projection) return;

  std::array<camera::Sample, 48> tracks;
  for (size_t i = 0; i < tracks.size(); ++i) {
    const float x = 1.f + (static_cast<float>(i % 8) - 3.5f) * 0.4f;
    const float y = (static_cast<float>(i / 8) - 2.5f) * 0.35f;
    const float z = -4.f - static_cast<float>(i % 5);
    const auto project = [&](float eye_x, float eye_z) -> std::array<float, 3> {
      const float depth = eye_z - z;
      return {0.5f + (x - eye_x) * matrix[0] / (2.f * depth),
              0.5f - y * matrix[5] / (2.f * depth), 0.25f / depth};
    };
    const auto [cu, cv, cd] = project(current_x, current_z);
    const auto [pu, pv, pd] = project(previous_x, previous_z);
    tracks[i] = {.current_u = cu, .current_v = cv, .previous_u = pu, .previous_v = pv,
                 .current_depth = cd, .previous_depth = pd, .confidence = 1.f, .visible = 1.f};
  }

  const camera::internal::CameraMatrices current{.view = current_view, .projection = *projection};
  camera::internal::CameraMatrices previous{.view = previous_view, .projection = *projection};
  const auto score = camera::internal::Reproject(current, previous, MAIN_VIEW.width, MAIN_VIEW.height, tracks, true);
  Check(score.Fits() && score.matches == tracks.size(), "handedness-changing views reproject translated world points");
  previous.view[14] += 0.5f;
  Check(!camera::internal::Reproject(current, previous, MAIN_VIEW.width, MAIN_VIEW.height, tracks, true).Fits(),
        "incorrect view translation fails reprojection");
}

camera::FrameTarget Target(uint64_t sequence, uint64_t epoch = 1) {
  return {.source = SOURCE, .frame = {.epoch = epoch, .sequence = sequence}, .viewport = MAIN_VIEW, .jitter_ndc = JITTER};
}

void BindMain(camera::Observer* observer, uint64_t list, uint64_t depth_view = MAIN_DSV, uint64_t depth_resource = MAIN_DEPTH) {
  observer->BindViewport(list, MAIN_VIEW);
  observer->BindDepth(list, depth_view, depth_resource);
}

void BindD11(camera::Observer* observer, uint64_t list, uint64_t size = 64) {
  observer->BindBuffer(list, 1, 0, 2, 11, VIEW_BUFFER, 128, size);
  observer->BindBuffer(list, 1, 0, 2, 6, PROJECTION_BUFFER, 32, size);
}

void WriteMatrixBuffers(camera::Observer* observer, float position, uint64_t list = 0) {
  const auto view = camera::internal::Transpose(View(position));
  const auto projection = Projection(true, false, true);
  std::array<std::byte, 256> view_bytes{};
  std::array<std::byte, 128> projection_bytes{};
  std::memcpy(view_bytes.data() + 128, view.data(), sizeof(view));
  std::memcpy(projection_bytes.data() + 32, projection.data(), sizeof(projection));
  observer->Write(SOURCE.device, list, VIEW_BUFFER, 0, UINT64_MAX, view_bytes.data());
  observer->Write(SOURCE.device, list, PROJECTION_BUFFER, 0, UINT64_MAX, projection_bytes.data());
}

struct D11Fixture {
  camera::Observer observer;

  camera::FrameView Capture(uint64_t id, float pos, uint64_t depth_view = MAIN_DSV, uint64_t depth_resource = MAIN_DEPTH,
                            uint32_t draw_count = 1) {
    const auto token = observer.Activate(SOURCE);
    if (id == 1) {
      observer.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
      observer.AddBuffer(SOURCE.device, VIEW_BUFFER, 256);
      observer.AddBuffer(SOURCE.device, PROJECTION_BUFFER, 128);
      if (draw_count > 1) {
        observer.AddBuffer(SOURCE.device, OBJECT_BUFFER, sizeof(camera::Matrix));
      }
    }
    WriteMatrixBuffers(&observer, pos);
    BindD11(&observer, LIST);
    BindMain(&observer, LIST, depth_view, depth_resource);
    for (uint32_t draw = 0; draw < draw_count; ++draw) {
      if (draw_count > 1) {
        const auto world = View(0.5f + static_cast<float>(draw) * 0.01f);
        observer.Write(SOURCE.device, 0, OBJECT_BUFFER, 0, sizeof(world), world.data());
        observer.BindBuffer(LIST, 1, 0, 2, 4, OBJECT_BUFFER, 0, sizeof(world));
      }
      observer.DrawGeometry(LIST);
    }
    return observer.SealFrame(token, Target(id)).value_or(camera::FrameView{});
  }
};

template <typename... Lists>
void NativeBatch(camera::Observer* observer, camera::DeviceQueue queue, bool graphics, Lists... native_lists) {
  const std::array<ID3D12CommandList*, sizeof...(Lists)> submitted{
      reinterpret_cast<ID3D12CommandList*>(static_cast<uintptr_t>(native_lists))...};
  observer->NativeSubmit(queue, graphics, submitted);
}

template <typename... Lists>
void ForeignBatch(camera::Observer* observer, camera::DeviceQueue queue, Lists... native_lists) {
  const std::array<ID3D12CommandList*, sizeof...(Lists)> submitted{
      reinterpret_cast<ID3D12CommandList*>(static_cast<uintptr_t>(native_lists))...};
  observer->NativeForeignSubmit(queue, submitted);
}

void TestD11Immediate() {
  D11Fixture fixture;
  auto& observe = fixture.observer;
  Check(!observe.Enabled(), "inactive before XeFG queue activation");
  const auto first = fixture.Capture(1, 0.01f);
  const auto second = fixture.Capture(2, 0.02f);
  const auto third = fixture.Capture(3, 0.24f);
  Check(first.surface.depth_resource == MAIN_DEPTH && third.surface.viewport == MAIN_VIEW, "real draw selects DSV and viewport");
  Check(!observe.FreezeSnapshot(third), "matrices alone cannot qualify a camera");
  const auto tracks = Tracks(0.02f, 0.24f, true, false);
  auto wrong = third;
  wrong.surface.depth_view = SHADOW_DSV;
  Check(!observe.ValidateCompleted({second, wrong, tracks, true}), "mismatched draw surface rejected");
  Check(observe.ValidateCompleted({second, third, tracks, true}), "completed native reprojection locks D11 binding");
  const auto third_snapshot = observe.FreezeSnapshot(third);
  const auto fourth = fixture.Capture(4, 0.29f);
  const auto snapshot = observe.FreezeSnapshot(fourth);
  Check(snapshot && third_snapshot && snapshot->view_binding.version != third_snapshot->view_binding.version,
        "current draw supplies current bytes and write version before current readback");
  Check(snapshot && snapshot->frame.source == SOURCE && snapshot->view == View(0.29f)
            && snapshot->projection == Projection(true, false, false),
        "row-major split view and no-jitter projection");
  Check(snapshot && snapshot->view_binding.location.slot == 11 && snapshot->view_binding.location.offset == 128
            && snapshot->projection_binding.location.slot == 6 && snapshot->depth_direction == camera::DepthDirection::REVERSED,
        "actual CB range, slot and reverse depth represented");
  Check(!observe.FreezeSnapshot(third), "stale sealed frame rejected after new frame");
  Check(observe.Diagnostics(SOURCE).status == camera::CaptureStatus::READY && observe.Diagnostics(SOURCE).legal_updates == 2,
        "Ready and legal D11 updates reported");

  auto token = observe.Activate(SOURCE);
  observe.MapWrite(SOURCE.device, VIEW_BUFFER, 128, 64, false);
  observe.Unmap(SOURCE.device, VIEW_BUFFER);
  observe.DrawGeometry(LIST);
  const auto mapped = observe.SealFrame(token, Target(5));
  Check(mapped && !observe.FreezeSnapshot(*mapped), "write map invalidates overlapping bytes through unmap");
  Check(observe.Diagnostics(SOURCE).mapped_invalidations == 1, "write map invalidation counted");

  token = observe.Activate(SOURCE);
  WriteMatrixBuffers(&observe, 0.35f);
  observe.DrawGeometry(LIST);
  observe.Write(SOURCE.device, LIST, VIEW_BUFFER, 128, 64, nullptr);
  observe.DrawGeometry(LIST);
  const auto copied = observe.SealFrame(token, Target(6));
  Check(copied && !observe.FreezeSnapshot(*copied), "later unknown GPU copy cannot fall back to earlier draw bytes");

  token = observe.Activate(SOURCE);
  WriteMatrixBuffers(&observe, 0.36f);
  std::array<std::byte, 64> other_range{};
  observe.Write(SOURCE.device, 0, VIEW_BUFFER, 0, other_range.size(), other_range.data(), true);
  observe.DrawGeometry(LIST);
  const auto partial = observe.SealFrame(token, Target(7));
  Check(partial && !observe.FreezeSnapshot(*partial), "D11 update with unknown discard flags cannot reuse an unwritten range");

  token = observe.Activate(SOURCE);
  WriteMatrixBuffers(&observe, 0.36f);
  observe.DrawGeometry(LIST);
  const camera::Surface verified_view{.depth_view = MAIN_DSV, .depth_resource = MAIN_DEPTH, .viewport = MAIN_VIEW};
  observe.DrawGeometry(LIST, &verified_view, true);
  const auto swapped = observe.SealFrame(token, Target(8));
  Check(swapped && !observe.FreezeSnapshot(*swapped), "an unobserved D11 context change cannot resurrect an earlier draw value");

  token = observe.Activate(SOURCE);
  WriteMatrixBuffers(&observe, 0.37f);
  observe.DrawGeometry(LIST);
  auto no_jitter = Target(9);
  no_jitter.jitter_ndc.reset();
  const auto unknown = observe.SealFrame(token, no_jitter);
  Check(unknown && !observe.FreezeSnapshot(*unknown) && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::UNKNOWN_JITTER,
        "unknown jitter is preserved and depth candidate is available");
  observe.Forget(SOURCE);
  Check(!observe.Enabled() && !observe.WatchesDevice(SOURCE.device), "retiring XeFG queue stops observation");
}

void TestD11DepthOnlyObservation() {
  D11Fixture fixture;
  auto& observe = fixture.observer;
  fixture.Capture(1, 0.01f);
  const auto previous = fixture.Capture(2, 0.02f);
  const auto current = fixture.Capture(3, 0.24f);
  const auto initial_tracks = Tracks(0.02f, 0.24f, true, false);
  Check(observe.ValidateCompleted({previous, current, initial_tracks, true}) && observe.FreezeSnapshot(current),
        "live matrix observation can validate the native camera");

  auto token = observe.Activate(SOURCE, false);
  WriteMatrixBuffers(&observe, 0.29f);
  const auto skipped = observe.ImmediateBindings(LIST);
  observe.DrawGeometry(LIST);
  const auto depth_only = observe.SealFrame(token, Target(4));
  const auto diagnostics = observe.Diagnostics(SOURCE);
  Check(skipped && skipped->ranges.empty() && diagnostics.provenance.scanned_windows == 0 && diagnostics.bound_draw_states == 0,
        "depth observation does not verify constant bindings or scan matrices");
  Check(depth_only && depth_only->surface.depth_resource == MAIN_DEPTH && depth_only->surface.viewport == MAIN_VIEW,
        "the same draw proves depth for an explicit source");
  Check(depth_only && !observe.FreezeSnapshot(*depth_only) && !observe.FreezeSnapshot(current),
        "a depth-only interval does not publish a camera from old validation");

  token = observe.Activate(SOURCE);
  const auto resumed = observe.ImmediateBindings(LIST);
  observe.DrawGeometry(LIST);
  const auto from_retained_bytes = observe.SealFrame(token, Target(5));
  const auto preceding = fixture.Capture(6, 0.30f);
  const auto next = fixture.Capture(7, 0.52f);
  const auto resumed_tracks = Tracks(0.30f, 0.52f, true, false);
  Check(resumed && resumed->ranges.size() == 2 && from_retained_bytes
            && observe.ValidateCompleted({preceding, next, resumed_tracks, true}),
        "a later native pair validates using the still-current binding bytes");
  const auto restored = observe.FreezeSnapshot(next);
  Check(restored && restored->view == View(0.52f) && restored->projection == Projection(true, false, false),
        "native observation resumes with current matrices");
}

void TestD11MatrixObservationBoundaries() {
  constexpr uint64_t device_identity = 1001;
  D11Fixture fixture;
  auto& observe = fixture.observer;
  fixture.Capture(1, 0.02f);
  const auto token = observe.Activate(SOURCE, false, device_identity);
  const auto depth_only = observe.ImmediateBindings(LIST);
  observe.BeginDx11MatrixObservation(SOURCE.device);
  const auto unrelated = observe.ImmediateBindings(LIST);
  Check(unrelated && unrelated->ranges.empty(), "a proxy interface pointer does not identify the native device");
  observe.BeginDx11MatrixObservation(device_identity);
  const auto first_geometry = observe.ImmediateBindings(LIST);
  Check(first_geometry && first_geometry->token == token && first_geometry->ranges.size() == 2,
        "native creation restores full capture before its first draw");
  if (!depth_only || !first_geometry) return;
  const camera::Surface verified{.depth_view = MAIN_DSV, .depth_resource = MAIN_DEPTH, .viewport = MAIN_VIEW};
  observe.DrawGeometry(LIST, &verified, false, &*depth_only);
  const auto depth_on_transition = observe.SealFrame(token, Target(2));
  Check(depth_on_transition && observe.Diagnostics(SOURCE).provenance.bindings_unproven,
        "racing activation preserves depth without claiming unverified matrices");

  const auto late_token = observe.Activate(SOURCE, false, device_identity);
  observe.DrawGeometry(LIST, &verified);
  observe.BeginDx11MatrixObservation(device_identity);
  const auto late = observe.ImmediateBindings(LIST);
  Check(late && late->ranges.empty() && observe.SealFrame(late_token, Target(3)),
        "creation after a draw leaves its interval in depth-only mode");

  const auto fresh = observe.Activate(SOURCE, true, device_identity);
  observe.DrawGeometry(LIST, &verified, false, &*first_geometry);
  Check(!observe.SealFrame(fresh, Target(4)) && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::INCOMPLETE,
        "a changed interval cannot use an earlier binding proof");
}

void TestD11IndirectBeforeMatrixObservation() {
  constexpr uint64_t device_identity = 1001;
  D11Fixture fixture;
  auto& observe = fixture.observer;
  fixture.Capture(1, 0.02f);

  const auto immediate = observe.Activate(SOURCE, false, device_identity);
  observe.IndirectCommands(LIST, true);
  observe.BeginDx11MatrixObservation(device_identity);
  const auto after_indirect = observe.ImmediateBindings(LIST);
  observe.DrawGeometry(LIST);
  Check(after_indirect && after_indirect->ranges.empty() && observe.SealFrame(immediate, Target(2)),
        "an executed indirect draw prevents a late matrix start while preserving depth");

  constexpr uint64_t deferred = 80, finished = 81;
  observe.Activate(SOURCE, false, device_identity);
  observe.AddList(deferred, 180, SOURCE.device, ListKind::D11_DEFERRED);
  observe.AddList(finished, 181, SOURCE.device, ListKind::D11_FINISHED);
  observe.IndirectCommands(deferred, true);
  observe.CloseList(deferred);
  observe.ExecuteSecondary(finished, deferred);
  observe.BeginDx11MatrixObservation(device_identity);
  const auto before_execute = observe.ImmediateBindings(LIST);
  Check(before_execute && before_execute->ranges.size() == 2,
        "recording alone does not prevent an early matrix start");

  observe.Activate(SOURCE, false, device_identity);
  observe.ExecuteSecondary(LIST, finished);
  observe.BeginDx11MatrixObservation(device_identity);
  const auto after_execute = observe.ImmediateBindings(LIST);
  Check(after_execute && after_execute->ranges.empty(),
        "executing a deferred indirect draw prevents a late matrix start");
}

void TestDrawSelectionAndPhase() {
  D11Fixture fixture;
  auto& observe = fixture.observer;
  const auto first = fixture.Capture(1, 0.01f);
  const auto second = fixture.Capture(2, 0.02f);
  const auto delayed = fixture.Capture(3, 0.03f);
  const auto real_tracks = Tracks(0.02f, 0.24f, true, false);
  Check(!observe.ValidateCompleted({second, delayed, real_tracks, true}), "one-frame late camera fails reprojection");
  const auto constant_phase = Tracks(0.02f, 0.03f, true, false);
  Check(!observe.ValidateCompleted({second, delayed, constant_phase, true}), "constant-motion pair cannot prove phase");
  Check(!observe.ValidateCompleted({first, delayed, real_tracks, true}), "non-adjacent pair cannot prove phase");

  auto token = observe.Activate(SOURCE);
  WriteMatrixBuffers(&observe, 0.25f);
  observe.DrawGeometry(LIST);
  observe.BindDepth(LIST, SHADOW_DSV, SHADOW_DEPTH);
  observe.DrawGeometry(LIST);
  Check(!observe.SealFrame(token, Target(4)) && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::AMBIGUOUS_DEPTH,
        "two DSVs on target viewport rejected without producer depth identity");

  token = observe.Activate(SOURCE);
  BindMain(&observe, LIST);
  observe.DrawGeometry(LIST);
  observe.BindDepth(LIST, SHADOW_DSV, SHADOW_DEPTH);
  observe.DrawGeometry(LIST);
  auto explicit_depth = Target(5);
  explicit_depth.depth_resource = MAIN_DEPTH;
  const auto chosen = observe.SealFrame(token, explicit_depth);
  Check(chosen && chosen->surface.depth_view == MAIN_DSV, "known native depth selects the matching real DSV");
  Check(!observe.SealFrame(token, explicit_depth), "one observation interval cannot tag two frames");

  token = observe.Activate(SOURCE);
  observe.BindViewport(LIST, SHADOW_VIEW);
  observe.DrawGeometry(LIST);
  Check(!observe.SealFrame(token, Target(6)) && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::NO_DEPTH_DRAW,
        "shadow viewport does not qualify for main view");
}

void TestAlternatingDepthAttachments() {
  D11Fixture fixture;
  auto& observe = fixture.observer;
  fixture.Capture(1, 0.01f);
  const auto second = fixture.Capture(2, 0.02f, ALT_DSV, ALT_DEPTH);
  const auto third = fixture.Capture(3, 0.24f);
  const auto tracks = Tracks(0.02f, 0.24f, true, false);
  auto misidentified = second;
  misidentified.surface.depth_resource = MAIN_DEPTH;
  Check(!observe.ValidateCompleted({misidentified, third, tracks, true}), "wrong resource for the previous frame is rejected");
  Check(observe.ValidateCompleted({second, third, tracks, true}), "different sealed depth attachments validate in consecutive frames");
  const auto fourth = fixture.Capture(4, 0.31f, ALT_DSV, ALT_DEPTH);
  const auto snapshot = observe.FreezeSnapshot(fourth);
  Check(snapshot && snapshot->frame.surface.depth_resource == ALT_DEPTH && snapshot->view == View(0.31f),
        "alternating depth resources keep the camera lock and publish only current depth identity");
  observe.RemoveDepthView(SOURCE.device, ALT_DSV);
  Check(!observe.FreezeSnapshot(fourth), "destroyed depth view retires the live snapshot claim");
  const auto fifth = fixture.Capture(5, 0.40f);
  const auto delayed = Tracks(0.24f, 0.31f, true, false);
  Check(observe.ValidateCompleted({third, fourth, delayed, true}) && observe.FreezeSnapshot(fifth),
        "retiring one depth view preserves its sealed historical evidence and the alternate live claim");
}

constexpr camera::DepthSubresource D11_DEPTH_SUBRESOURCE{
    .format = DXGI_FORMAT_D24_UNORM_S8_UINT, .dimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY};

void TestZeroCandidateProvenance() {
  enum class Gap { MAP_VIEW,
                   JOINT_VIEW_PROJECTION,
                   DISJOINT_DRAWS,
                   UNVERIFIED_BINDING };
  const auto capture = [](Gap gap) {
    camera::Observer observe;
    const auto interval = observe.Activate(SOURCE);
    observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
    constexpr uint64_t unrelated = 255;
    for (auto resource : {VIEW_BUFFER, PROJECTION_BUFFER, OBJECT_BUFFER, unrelated}) {
      observe.AddBuffer(SOURCE.device, resource, sizeof(camera::Matrix));
    }
    const auto view = View(0.2f);
    const auto projection = Projection(true, false, true);
    auto vp = projection;
    vp[12] += view[12] * projection[0];
    const camera::Matrix zero{};
    observe.Write(SOURCE.device, 0, VIEW_BUFFER, 0, UINT64_MAX,
                  gap == Gap::JOINT_VIEW_PROJECTION ? vp.data() : view.data());
    observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 0, UINT64_MAX, projection.data());
    observe.Write(SOURCE.device, 0, OBJECT_BUFFER, 0, UINT64_MAX, zero.data());
    const auto mapped = (gap == Gap::MAP_VIEW ? VIEW_BUFFER : unrelated);
    observe.MapWrite(SOURCE.device, mapped, 0, UINT64_MAX, true);
    observe.Unmap(SOURCE.device, mapped);
    BindMain(&observe, LIST);
    const auto bind = [&observe](uint32_t slot, uint64_t resource) {
      observe.BindBuffer(LIST, 1, 0, 0, slot, resource, 0, sizeof(camera::Matrix));
    };
    bind(0, OBJECT_BUFFER);
    bind(1, VIEW_BUFFER);
    const bool start_with_pair = gap == Gap::MAP_VIEW || gap == Gap::JOINT_VIEW_PROJECTION;
    bind(2, start_with_pair ? PROJECTION_BUFFER : 0);
    observe.DrawGeometry(LIST);
    if (gap == Gap::DISJOINT_DRAWS) {
      bind(1, 0);
      bind(2, PROJECTION_BUFFER);
    }
    observe.DrawGeometry(LIST);
    if (gap == Gap::UNVERIFIED_BINDING) {
      bind(2, PROJECTION_BUFFER);
      const camera::Surface surface{.depth_view = MAIN_DSV, .depth_resource = MAIN_DEPTH, .viewport = MAIN_VIEW};
      observe.DrawGeometry(LIST, &surface, true);
    } else {
      bind(0, 0);
      bind(1, 0);
      bind(2, 0);
      observe.DrawGeometry(LIST);
    }
    auto target = Target(1);
    target.jitter_ndc.reset();
    observe.SealFrame(interval, target);
    return observe.Diagnostics(SOURCE);
  };

  for (const auto gap : {Gap::MAP_VIEW, Gap::JOINT_VIEW_PROJECTION, Gap::DISJOINT_DRAWS, Gap::UNVERIFIED_BINDING}) {
    const auto diagnostics = capture(gap);
    Check(diagnostics.status == camera::CaptureStatus::UNKNOWN_JITTER && diagnostics.summary_candidates == 0
              && diagnostics.legal_updates == 3 && diagnostics.mapped_invalidations == 1
              && diagnostics.draw_states == 3 && diagnostics.bound_draw_states == 2,
          "each input gap keeps the same existing zero-candidate telemetry");
    const auto& evidence = diagnostics.provenance;
    switch (gap) {
      case Gap::MAP_VIEW:
        Check(evidence.map_invalidated_ranges == 2 && evidence.cpu_byte_ranges == 4 && evidence.projection_only_draws == 2,
              "bound ranges identify the write-map loss even when other bytes are current");
        break;
      case Gap::JOINT_VIEW_PROJECTION:
        Check(evidence.map_invalidated_ranges == 0 && evidence.cpu_byte_ranges == 6 && evidence.finite_windows == 3
                  && evidence.max_active_v_fields == 0 && evidence.projection_only_draws == 2,
              "joint VP bytes plus explicit P reach discovery without a supported V field");
        break;
      case Gap::DISJOINT_DRAWS:
        Check(evidence.max_active_v_fields == 1 && evidence.max_active_p_fields == 1 && evidence.view_only_draws == 1
                  && evidence.projection_only_draws == 1 && evidence.view_projection_draws == 0,
              "view and projection field peaks do not imply same-draw cooccurrence");
        break;
      case Gap::UNVERIFIED_BINDING:
        Check(evidence.bindings_unproven && evidence.first_unproven_draw == 3 && evidence.discovery_draws == 2
                  && evidence.view_only_draws == 2,
              "the native binding veto reports its draw and the observed discovery prefix");
        break;
    }
  }
}

void TestSelectedDepthProvenance() {
  camera::Observer observe;
  const auto interval = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  constexpr uint64_t partial = 250, nonfinite = 251, never_observed = 252, mapped = 253, overwritten = 254, unknown = 255;
  const std::array ranges{VIEW_BUFFER, PROJECTION_BUFFER, partial, nonfinite, never_observed, mapped, overwritten, unknown};
  for (uint32_t index = 0; index < ranges.size(); ++index) {
    observe.AddBuffer(SOURCE.device, ranges[index], sizeof(camera::Matrix));
    observe.BindBuffer(LIST, 1, 0, 0, index, ranges[index], 0, sizeof(camera::Matrix));
  }
  const auto view = View(0.2f);
  const auto column_layout = camera::internal::Transpose(view);
  const auto projection = Projection(true, false, true);
  const camera::Matrix zero{};
  auto nan = zero;
  nan[0] = std::numeric_limits<float>::quiet_NaN();
  observe.Write(SOURCE.device, 0, VIEW_BUFFER, 0, UINT64_MAX, column_layout.data());
  observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 0, UINT64_MAX, projection.data());
  observe.Write(SOURCE.device, 0, partial, 0, 32, zero.data());
  observe.Write(SOURCE.device, 0, nonfinite, 0, UINT64_MAX, nan.data());
  observe.Write(SOURCE.device, 0, mapped, 0, UINT64_MAX, zero.data());
  observe.MapWrite(SOURCE.device, mapped, 0, sizeof(camera::Matrix), false);
  observe.Unmap(SOURCE.device, mapped);
  observe.Write(SOURCE.device, 0, overwritten, 0, UINT64_MAX, zero.data());
  observe.Write(SOURCE.device, 0, overwritten, 0, UINT64_MAX, nullptr);
  observe.Write(SOURCE.device, 0, unknown, 0, 32, nullptr);

  auto unrelated_viewport = MAIN_VIEW;
  ++unrelated_viewport.x;
  const camera::Surface different_viewport{.depth_view = MAIN_DSV, .depth_resource = MAIN_DEPTH, .viewport = unrelated_viewport, .depth_subresource = D11_DEPTH_SUBRESOURCE};
  observe.DrawGeometry(LIST, &different_viewport, true);
  observe.BindViewport(LIST, MAIN_VIEW);
  observe.BindDepth(LIST, MAIN_DSV, MAIN_DEPTH, {}, D11_DEPTH_SUBRESOURCE);
  observe.DrawGeometry(LIST);
  observe.Write(SOURCE.device, 0, VIEW_BUFFER, 0, UINT64_MAX, zero.data());
  observe.BindDepth(LIST, ALT_DSV, MAIN_DEPTH, {}, D11_DEPTH_SUBRESOURCE);
  observe.DrawGeometry(LIST);
  observe.Write(SOURCE.device, 0, VIEW_BUFFER, 0, UINT64_MAX, view.data());
  observe.DrawGeometry(LIST);
  observe.DrawGeometry(LIST);
  auto target = Target(1);
  target.depth_view = ALT_DSV;
  const auto frame = observe.SealFrame(interval, target);
  const auto diagnostics = observe.Diagnostics(SOURCE);
  const auto& evidence = diagnostics.provenance;
  Check(frame && frame->surface.depth_view == ALT_DSV && diagnostics.draw_states == 4
            && !evidence.bindings_unproven && evidence.first_unproven_draw == 0,
        "main-depth aliases share diagnostics while the same attachment in another viewport is excluded");
  Check(evidence.bound_ranges == 32 && evidence.cpu_byte_ranges == 16 && evidence.never_legal_ranges == 4
            && evidence.map_invalidated_ranges == 4 && evidence.overwritten_ranges == 4 && evidence.unknown_ranges == 4,
        "each bound range reports evidence presence or its supported missing reason");
  Check(evidence.scanned_windows == 6 && evidence.known64_windows == 5 && evidence.finite_windows == 4,
        "window checks distinguish gaps and nonfinite bytes without rescanning unchanged bindings");
  Check(evidence.discovery_draws == 4 && evidence.max_active_v_fields == 1 && evidence.max_active_p_fields == 1
            && evidence.view_projection_draws == 3 && evidence.projection_only_draws == 1,
        "both matrix layouts are recognized and inactive fields cannot count as same-draw evidence");
}

void TestD11DepthViewAliases() {
  D11Fixture fixture;
  auto& observe = fixture.observer;
  fixture.Capture(1, 0.01f);
  const auto start = [&](float position) {
    const auto token = observe.Activate(SOURCE);
    WriteMatrixBuffers(&observe, position);
    return token;
  };
  const auto draw = [&](uint64_t view) {
    observe.BindDepth(LIST, view, MAIN_DEPTH, {}, D11_DEPTH_SUBRESOURCE);
    observe.DrawGeometry(LIST);
  };
  const auto capture = [&](uint64_t sequence, float position) {
    const auto token = start(position);
    draw(MAIN_DSV);
    draw(ALT_DSV);
    draw(SHADOW_DSV);
    return observe.SealFrame(token, Target(sequence)).value_or(camera::FrameView{});
  };
  const auto second = capture(2, 0.02f);
  const auto third = capture(3, 0.24f);
  const auto diagnostics = observe.Diagnostics(SOURCE);
  Check(second.surface.depth_view == MAIN_DSV && third.surface.depth_view == MAIN_DSV
            && diagnostics.matching_views == 1 && diagnostics.summary_surfaces == 1 && diagnostics.bound_draw_states == 3,
        "same native subresource and viewport count every alias draw as one surface");
  const auto tracks = Tracks(0.02f, 0.24f, true, false);
  auto wrong_identity = second;
  wrong_identity.surface.depth_view = ALT_DSV;
  Check(!observe.ValidateCompleted({wrong_identity, third, tracks, true})
            && observe.ValidateCompleted({second, third, tracks, true}),
        "observed aliases share draw evidence and retain exact sealed frame identity");

  auto token = start(0.31f);
  draw(MAIN_DSV);
  draw(ALT_DSV);
  draw(SHADOW_DSV);
  const auto observed = observe.ObservedViews(SOURCE, token);
  Check(observed.size() == 1 && observed.front().depth_view == MAIN_DSV,
        "the producer sees one same-subresource surface with an actual observed handle");
  auto target = Target(4);
  target.depth_view = ALT_DSV;
  const auto fourth = observe.SealFrame(token, target);
  const auto snapshot = fourth ? observe.FreezeSnapshot(*fourth) : std::nullopt;
  Check(snapshot && snapshot->frame.surface.depth_view == ALT_DSV && snapshot->view == View(0.31f),
        "an explicitly observed alias resolves the common camera and keeps its real DSV handle");
  observe.RemoveDepthView(SOURCE.device, MAIN_DSV);
  Check(fourth && !observe.FreezeSnapshot(*fourth), "retiring the representative revokes a snapshot sealed with a different alias");

  token = start(0.40f);
  draw(MAIN_DSV);
  WriteMatrixBuffers(&observe, 0.65f);
  draw(ALT_DSV);
  WriteMatrixBuffers(&observe, 0.40f);
  draw(MAIN_DSV);
  const auto conflict = observe.SealFrame(token, Target(5));
  Check(conflict && !observe.FreezeSnapshot(*conflict), "camera conflict on an alias stays sticky after same-domain restoration");

  token = start(0.50f);
  draw(MAIN_DSV);
  observe.MapWrite(SOURCE.device, VIEW_BUFFER, 0, UINT64_MAX, true);
  observe.Unmap(SOURCE.device, VIEW_BUFFER);
  draw(ALT_DSV);
  WriteMatrixBuffers(&observe, 0.50f);
  draw(MAIN_DSV);
  const auto unknown = observe.SealFrame(token, Target(6));
  Check(unknown && !observe.FreezeSnapshot(*unknown), "an alias draw with unproven bound bytes taints the common camera");

  const auto clean = capture(7, 0.60f);
  Check(observe.FreezeSnapshot(clean).has_value(), "a new interval with complete alias evidence can publish the existing camera lock");
  observe.RemoveDepthView(SOURCE.device, SHADOW_DSV);
  Check(!observe.FreezeSnapshot(clean), "retiring a nonselected alias also revokes the live claim");

  token = start(0.70f);
  draw(MAIN_DSV);
  const camera::Surface unverified_alias{.depth_view = ALT_DSV, .depth_resource = MAIN_DEPTH, .viewport = MAIN_VIEW, .depth_subresource = D11_DEPTH_SUBRESOURCE};
  observe.DrawGeometry(LIST, &unverified_alias, true);
  draw(MAIN_DSV);
  const auto unverified = observe.SealFrame(token, Target(8));
  Check(unverified && !observe.FreezeSnapshot(*unverified),
        "a draw whose native binding could not be verified invalidates the common depth domain");
}

void TestD11DepthViewAliasBoundaries() {
  D11Fixture fixture;
  auto& observe = fixture.observer;
  fixture.Capture(1, 0.01f);
  const auto draw = [&](uint64_t view, uint64_t depth, std::optional<camera::DepthSubresource> subresource) {
    observe.BindDepth(LIST, view, depth, {}, subresource);
    observe.DrawGeometry(LIST);
  };
  uint64_t sequence = 2;
  const auto ambiguous = [&](uint64_t depth, std::optional<camera::DepthSubresource> subresource) {
    const auto token = observe.Activate(SOURCE);
    draw(MAIN_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
    draw(ALT_DSV, depth, subresource);
    return !observe.SealFrame(token, Target(sequence++))
           && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::AMBIGUOUS_DEPTH;
  };
  auto distinct = D11_DEPTH_SUBRESOURCE;
  distinct.mip = 1;
  Check(ambiguous(MAIN_DEPTH, distinct), "different native depth mips remain distinct");
  distinct = D11_DEPTH_SUBRESOURCE;
  distinct.first_slice = 1;
  Check(ambiguous(MAIN_DEPTH, distinct), "different native depth array slices remain distinct");
  distinct = D11_DEPTH_SUBRESOURCE;
  distinct.slice_count = 2;
  Check(ambiguous(MAIN_DEPTH, distinct), "different native depth array spans remain distinct");
  distinct = D11_DEPTH_SUBRESOURCE;
  distinct.dimension = D3D11_DSV_DIMENSION_TEXTURE2D;
  Check(ambiguous(MAIN_DEPTH, distinct), "different native view dimensions remain distinct");
  distinct = D11_DEPTH_SUBRESOURCE;
  distinct.format = DXGI_FORMAT_D32_FLOAT;
  Check(ambiguous(MAIN_DEPTH, distinct), "different depth view formats remain distinct");
  distinct = D11_DEPTH_SUBRESOURCE;
  distinct.flags = 4;
  Check(ambiguous(MAIN_DEPTH, distinct), "flags outside the native read-only mask remain part of identity");
  Check(ambiguous(MAIN_DEPTH, std::nullopt), "an unknown descriptor cannot alias a proven descriptor");
  Check(ambiguous(ALT_DEPTH, D11_DEPTH_SUBRESOURCE), "matching descriptors cannot alias different resources");

  auto token = observe.Activate(SOURCE);
  draw(MAIN_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  auto shifted = MAIN_VIEW;
  ++shifted.x;
  observe.BindViewport(LIST, shifted);
  draw(ALT_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  const auto observed = observe.ObservedViews(SOURCE, token);
  Check(observed.size() == 2 && observe.SealFrame(token, Target(sequence++)).has_value(),
        "same-sized native viewports with different origins remain separate");

  const auto capture_after_alias_destroy = [&](const camera::Viewport& target_viewport) {
    const auto interval = observe.Activate(SOURCE);
    observe.BindViewport(LIST, MAIN_VIEW);
    draw(MAIN_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
    draw(ALT_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
    observe.BindViewport(LIST, shifted);
    draw(MAIN_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
    observe.RemoveDepthView(SOURCE.device, ALT_DSV);
    draw(MAIN_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
    auto target = Target(sequence++);
    target.viewport = target_viewport;
    return observe.SealFrame(interval, target);
  };
  Check(!capture_after_alias_destroy(MAIN_VIEW) && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::NO_DEPTH_DRAW,
        "destroying a member revokes the domain where both aliases drew");
  const auto surviving = capture_after_alias_destroy(shifted);
  Check(surviving && surviving->surface.viewport == shifted && surviving->surface.depth_view == MAIN_DSV
            && observe.Diagnostics(SOURCE).draw_states == 2,
        "the surviving handle still seals its separate viewport after another alias is destroyed");

  observe.BindViewport(LIST, MAIN_VIEW);
  token = observe.Activate(SOURCE);
  draw(MAIN_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  draw(ALT_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  observe.RemoveDepthView(SOURCE.device, ALT_DSV);
  draw(MAIN_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  draw(ALT_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  Check(!observe.SealFrame(token, Target(sequence++)), "surviving or reused aliases cannot revive a retired active depth claim");

  token = observe.Activate(SOURCE);
  draw(MAIN_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  draw(ALT_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  observe.RemoveDepthView(SOURCE.device, ALT_DSV);
  draw(ALT_DSV, ALT_DEPTH, D11_DEPTH_SUBRESOURCE);
  auto target = Target(sequence++);
  target.depth_resource = ALT_DEPTH;
  target.depth_view = ALT_DSV;
  Check(!observe.SealFrame(token, target) && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::INCOMPLETE,
        "same-token handle reuse on a different resource cannot substitute a depth claim");

  token = observe.Activate(SOURCE);
  draw(MAIN_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  draw(ALT_DSV, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  target = Target(sequence++);
  target.jitter_ndc.reset();
  Check(observe.SealFrame(token, target).has_value()
            && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::UNKNOWN_JITTER,
        "a later token can observe fresh aliases and keeps absent jitter unknown");

  token = observe.Activate(SOURCE);
  for (size_t i = 0; i <= camera::internal::MAX_DEPTH_VIEWS_PER_SURFACE; ++i) {
    draw(5000 + i, MAIN_DEPTH, D11_DEPTH_SUBRESOURCE);
  }
  Check(!observe.SealFrame(token, Target(sequence)) && observe.Diagnostics(SOURCE).summary_budget_hits == 1,
        "alias-handle budget exhaustion cannot certify a partially observed domain");
}

struct CountedDepth final : IUnknown {
  explicit CountedDepth(camera::Observer* observer) : observer(observer) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** result) override {
    *result = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {
    ++adds;
    return ++references;
  }
  ULONG STDMETHODCALLTYPE Release() override {
    ++releases;
    static_cast<void>(observer->Diagnostics(SOURCE));
    return --references;
  }

  camera::Observer* observer;
  ULONG references = 1;
  unsigned adds = 0, releases = 0;
};

void TestDepthResourceLifetime() {
  camera::Observer observe;
  CountedDepth depth(&observe);
  const auto resource = reinterpret_cast<uintptr_t>(static_cast<IUnknown*>(&depth));
  auto token = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  observe.BindViewport(LIST, MAIN_VIEW);
  observe.BindDepth(LIST, MAIN_DSV, resource, camera::internal::HoldDepth(resource));
  observe.DrawGeometry(LIST);
  observe.DrawGeometry(LIST);
  auto view = observe.SealFrame(token, Target(1));
  Check(view && view->surface.depth_owner.get() == &depth && depth.adds == 1,
        "draws reuse a single strong native resource reference for the depth binding");
  const camera::Surface identity{.depth_view = MAIN_DSV, .depth_resource = resource, .viewport = MAIN_VIEW};
  Check(view && view->surface == identity, "the depth holder is separate from frame identity comparison");
  observe.RemoveResource(SOURCE.device, resource);
  observe.Forget(SOURCE);
  Check(depth.references == 2 && depth.releases == 0, "the sealed consumer keeps depth alive after observer teardown");
  view.reset();
  Check(depth.references == 1 && depth.releases == 1, "the last published owner releases the depth exactly once");

  token = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  observe.BindDepth(LIST, MAIN_DSV, resource, camera::internal::HoldDepth(resource));
  observe.RemoveDepthView(SOURCE.device, MAIN_DSV);
  Check(token != 0 && depth.references == 1 && depth.releases == 2,
        "retiring the last binding releases outside the observer lock and permits a reentrant callback");
  observe.Forget(SOURCE);
}

void TestDeferredD11() {
  camera::Observer observe;
  auto token = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  observe.AddList(80, 180, SOURCE.device, ListKind::D11_DEFERRED);
  observe.AddList(81, 181, SOURCE.device, ListKind::D11_FINISHED);
  observe.AddBuffer(SOURCE.device, VIEW_BUFFER, 256);
  observe.AddBuffer(SOURCE.device, PROJECTION_BUFFER, 128);

  WriteMatrixBuffers(&observe, 0.01f, 80);
  BindD11(&observe, 80);
  BindMain(&observe, 80);
  observe.DrawGeometry(80);
  observe.CloseList(80);
  observe.ExecuteSecondary(81, 80);
  Check(observe.ObservedViews(SOURCE, token).empty(), "FinishCommandList alone does not publish camera or depth");
  observe.ExecuteSecondary(LIST, 81);
  const auto first = observe.SealFrame(token, Target(1));
  Check(first.has_value() && observe.Diagnostics(SOURCE).legal_updates == 2, "D11 recorded UpdateSubresource replays on actual Execute");

  const auto capture = [&observe](uint64_t sequence, uint64_t finished, float position) {
    const auto interval = observe.Activate(SOURCE);
    observe.AddList(finished, finished + 100, SOURCE.device, ListKind::D11_FINISHED);
    WriteMatrixBuffers(&observe, position, 80);
    BindD11(&observe, 80);
    BindMain(&observe, 80);
    observe.DrawGeometry(80);
    observe.CloseList(80);
    observe.ExecuteSecondary(finished, 80);
    observe.ExecuteSecondary(LIST, finished);
    return observe.SealFrame(interval, Target(sequence)).value_or(camera::FrameView{});
  };
  const auto second = capture(2, 82, 0.02f);
  const auto third = capture(3, 83, 0.24f);
  const auto tracks = Tracks(0.02f, 0.24f, true, false);
  Check(observe.ValidateCompleted({second, third, tracks, true}), "D11 replay data validates against native history");
  const auto fourth = capture(4, 84, 0.30f);
  const auto snapshot = observe.FreezeSnapshot(fourth);
  Check(snapshot && snapshot->view == View(0.30f) && snapshot->view_binding.command_list == 184
            && snapshot->view_binding.submission != 0,
        "D11 deferred snapshot identifies the executed list and submission");

  token = observe.Activate(SOURCE);
  observe.AddList(85, 185, SOURCE.device, ListKind::D11_FINISHED);
  WriteMatrixBuffers(&observe, 0.31f, 80);
  BindD11(&observe, 80);
  observe.BindViewport(80, MAIN_VIEW);
  observe.BindDepth(80, MAIN_DSV, MAIN_DEPTH, {}, D11_DEPTH_SUBRESOURCE);
  observe.DrawGeometry(80);
  observe.BindDepth(80, ALT_DSV, MAIN_DEPTH, {}, D11_DEPTH_SUBRESOURCE);
  observe.DrawGeometry(80);
  observe.CloseList(80);
  observe.ExecuteSecondary(85, 80);
  observe.RemoveDepthView(SOURCE.device, ALT_DSV);
  observe.ExecuteSecondary(LIST, 85);
  Check(!observe.SealFrame(token, Target(5)) && observe.Diagnostics(SOURCE).d11_unproven_secondary_executes == 1,
        "retiring a recorded alias prevents replay of its partial same-domain draw evidence");
}

void TestDeferredD11MappedProvenance() {
  for (const bool records_write : {false, true}) {
    D11Fixture fixture;
    fixture.Capture(1, 0.01f);
    auto& observe = fixture.observer;
    const auto token = observe.Activate(SOURCE);
    observe.MapWrite(SOURCE.device, VIEW_BUFFER, 0, UINT64_MAX, true);
    observe.Unmap(SOURCE.device, VIEW_BUFFER);
    WriteMatrixBuffers(&observe, 0.02f);

    observe.AddList(80, 180, SOURCE.device, ListKind::D11_DEFERRED);
    observe.AddList(81, 181, SOURCE.device, ListKind::D11_FINISHED);
    if (records_write) WriteMatrixBuffers(&observe, 0.03f, 80);
    observe.CloseList(80);
    observe.ExecuteSecondary(81, 80);
    observe.ExecuteSecondary(LIST, 81);
    observe.DrawGeometry(LIST);
    const auto sealed = observe.SealFrame(token, Target(2));
    const auto evidence = observe.Diagnostics(SOURCE).provenance;
    Check(sealed && evidence.bound_ranges == 2 && evidence.map_invalidated_ranges == 1 && evidence.unknown_ranges == 0
              && evidence.cpu_byte_ranges == 1 && evidence.finite_windows == 1 && evidence.projection_only_draws == 1,
          records_write ? "deferred write suppressed by map history retains its map attribution"
                        : "deferred playback invalidating previously mapped bytes reports the map attribution");
  }
}

void TestSurfaceBudgetDiagnostics() {
  camera::Observer observe;
  const auto token = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  BindMain(&observe, LIST);
  auto viewport = MAIN_VIEW;
  for (size_t i = 0; i < camera::internal::MAX_SURFACE_SUMMARIES; ++i) {
    viewport.x = MAIN_VIEW.x + static_cast<float>(i);
    observe.BindViewport(LIST, viewport);
    observe.DrawGeometry(LIST);
  }
  observe.DrawGeometry(LIST);
  Check(observe.ObservedViews(SOURCE, token).size() == camera::internal::MAX_SURFACE_SUMMARIES,
        "another draw of an existing view occupies no extra surface summary");
  ++viewport.x;
  observe.BindViewport(LIST, viewport);
  observe.DrawGeometry(LIST);
  const auto target = Target(1);
  Check(!observe.SealFrame(token, target), "the first surface over capacity rejects the frame");
  const auto status = observe.Diagnostics(SOURCE);
  Check(status.frame == target.frame && status.status == camera::CaptureStatus::INCOMPLETE
            && status.summary_surfaces == camera::internal::MAX_SURFACE_SUMMARIES && status.summary_budget_hits == 1
            && status.draw_budget_hits == 0
            && status.d11_unproven_secondary_executes == 0 && status.replayed_list_budget_hits == 0,
        "surface budget rejects truncated observations and retains its own cause");
}

void TestManyDrawsWithChangingObjectBuffers() {
  D11Fixture fixture;
  constexpr uint32_t draws = 512;
  const auto first = fixture.Capture(1, 0.01f, MAIN_DSV, MAIN_DEPTH, draws);
  const auto second = fixture.Capture(2, 0.02f, MAIN_DSV, MAIN_DEPTH, draws);
  const auto third = fixture.Capture(3, 0.24f, MAIN_DSV, MAIN_DEPTH, draws);
  const auto diagnostics = fixture.observer.Diagnostics(SOURCE);
  Check(first.surface.depth_resource == MAIN_DEPTH && diagnostics.summary_surfaces == 1
            && diagnostics.draw_states == draws && diagnostics.summary_budget_hits == 0 && diagnostics.summary_candidates < 8,
        "512 actual draws with changing bound object transforms occupy a fixed number of summaries");
  const auto tracks = Tracks(0.02f, 0.24f, true, false);
  Check(fixture.observer.ValidateCompleted({second, third, tracks, true}),
        "the shared camera wins reprojection while object candidates are conflicted");
  const auto snapshot = fixture.observer.FreezeSnapshot(third);
  Check(snapshot && snapshot->view == View(0.24f) && snapshot->view_binding.location.resource == VIEW_BUFFER,
        "the frame publishes the actual camera binding across the old draw-state threshold");
}

void TestCandidateDiscoveryAndCooccurrence() {
  D11Fixture fixture;
  auto& observe = fixture.observer;
  auto token = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  observe.AddBuffer(SOURCE.device, VIEW_BUFFER, 256);
  observe.AddBuffer(SOURCE.device, PROJECTION_BUFFER, 128);
  BindMain(&observe, LIST);
  WriteMatrixBuffers(&observe, 0.01f);
  observe.BindBuffer(LIST, 1, 0, 2, 11, VIEW_BUFFER, 128, 64);
  observe.DrawGeometry(LIST);
  observe.BindBuffer(LIST, 1, 0, 2, 11, 0, 0, 0);
  observe.BindBuffer(LIST, 1, 0, 2, 6, PROJECTION_BUFFER, 32, 64);
  observe.DrawGeometry(LIST);
  const auto separate = observe.SealFrame(token, Target(1));
  Check(separate && observe.Diagnostics(SOURCE).summary_candidates == 0,
        "isolated V-only and P-only draws do not nominate a cross-buffer pair");

  token = observe.Activate(SOURCE);
  observe.DrawGeometry(LIST);
  BindD11(&observe, LIST);
  observe.DrawGeometry(LIST);
  const auto late = observe.SealFrame(token, Target(2));
  Check(late && observe.Diagnostics(SOURCE).deferred_candidates == 1,
        "a newly discovered pair on the second draw is deferred to the next token");
  const auto third = fixture.Capture(3, 0.02f);
  Check(observe.Diagnostics(SOURCE).deferred_candidates == 0, "next-token seed can be observed from the first draw");
  const auto fourth = fixture.Capture(4, 0.24f);
  const auto premature = Tracks(0.02f, 0.24f, true, false);
  Check(!observe.ValidateCompleted({third, fourth, premature, true}),
        "the late original frame cannot fill the three-frame proof retrospectively");
  const auto fifth = fixture.Capture(5, 0.51f);
  const auto ready = Tracks(0.24f, 0.51f, true, false);
  Check(observe.ValidateCompleted({fourth, fifth, ready, true}) && observe.FreezeSnapshot(fifth),
        "three consecutive eligible frames are sufficient for the learned pair");

  token = observe.Activate(SOURCE);
  WriteMatrixBuffers(&observe, 0.55f);
  observe.DrawGeometry(LIST);
  observe.BindBuffer(LIST, 1, 0, 2, 6, 0, 0, 0);
  WriteMatrixBuffers(&observe, 0.75f);
  observe.DrawGeometry(LIST);
  WriteMatrixBuffers(&observe, 0.55f);
  BindD11(&observe, LIST);
  observe.DrawGeometry(LIST);
  const auto coherent = observe.SealFrame(token, Target(6));
  const auto snapshot = coherent ? observe.FreezeSnapshot(*coherent) : std::nullopt;
  Check(snapshot && snapshot->view == View(0.55f), "a changed V on an isolated draw does not conflict with joint uses");

  token = observe.Activate(SOURCE);
  WriteMatrixBuffers(&observe, 0.60f);
  observe.DrawGeometry(LIST);
  WriteMatrixBuffers(&observe, 0.75f);
  observe.DrawGeometry(LIST);
  WriteMatrixBuffers(&observe, 0.60f);
  observe.DrawGeometry(LIST);
  const auto changed = observe.SealFrame(token, Target(7));
  Check(changed && !observe.FreezeSnapshot(*changed), "A/B/A on actual joint draws is a sticky conflict");

  token = observe.Activate(SOURCE);
  WriteMatrixBuffers(&observe, 0.65f);
  observe.DrawGeometry(LIST);
  observe.MapWrite(SOURCE.device, VIEW_BUFFER, 128, 64, false);
  observe.Unmap(SOURCE.device, VIEW_BUFFER);
  observe.DrawGeometry(LIST);
  WriteMatrixBuffers(&observe, 0.65f);
  observe.DrawGeometry(LIST);
  const auto unknown = observe.SealFrame(token, Target(8));
  Check(unknown && !observe.FreezeSnapshot(*unknown), "valid/unknown/valid on joint draws is a sticky conflict");
  const auto fresh = fixture.Capture(9, 0.65f);
  Check(observe.FreezeSnapshot(fresh).has_value(), "a new token with complete joint evidence can recover");
  observe.RemoveResource(SOURCE.device, VIEW_BUFFER);
  observe.AddBuffer(SOURCE.device, VIEW_BUFFER, 256);
  Check(!observe.FreezeSnapshot(fresh), "reusing a retired resource handle cannot revive a sealed summary");
}

void TestLateProjectionInSameBindingRange() {
  D11Fixture fixture;
  auto& observe = fixture.observer;
  const auto capture = [&observe](uint64_t sequence, float position) {
    const auto token = observe.Activate(SOURCE);
    if (sequence == 1) {
      observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
      observe.AddBuffer(SOURCE.device, VIEW_BUFFER, 256);
      observe.AddBuffer(SOURCE.device, PROJECTION_BUFFER, 128);
    }
    BindMain(&observe, LIST);
    WriteMatrixBuffers(&observe, position);
    const camera::Matrix zero{};
    observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 32, sizeof(zero), zero.data());
    observe.BindBuffer(LIST, 1, 0, 2, 11, 0, 0, 0);
    observe.BindBuffer(LIST, 1, 0, 2, 6, PROJECTION_BUFFER, 32, sizeof(zero));
    observe.DrawGeometry(LIST);
    const auto projection = Projection(true, false, true);
    if (sequence == 1) {
      for (uint32_t update = 0; update < 4000; ++update) {
        const auto& value = (update % 2 == 0 ? projection : zero);
        observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 32, sizeof(value), value.data());
        observe.DrawGeometry(LIST);
      }
    }
    observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 32, sizeof(projection), projection.data());
    observe.BindBuffer(LIST, 1, 0, 2, 11, VIEW_BUFFER, 128, 64);
    observe.DrawGeometry(LIST);
    return observe.SealFrame(token, Target(sequence)).value_or(camera::FrameView{});
  };

  const auto first = capture(1, 0.01f);
  const auto discovery = observe.Diagnostics(SOURCE);
  Check(first.frame == Target(1).frame && discovery.summary_candidates == 1 && discovery.deferred_candidates == 1
            && discovery.summary_budget_hits == 0,
        "a zero-first projection range can nominate a late pair without charging repeated versions to the budget");
  const auto second = capture(2, 0.02f);
  const auto third = capture(3, 0.24f);
  const auto early = Tracks(0.02f, 0.24f, true, false);
  Check(!observe.ValidateCompleted({second, third, early, true}), "refreshing the range does not qualify its original late token");
  const auto fourth = capture(4, 0.51f);
  const auto tracks = Tracks(0.24f, 0.51f, true, false);
  Check(observe.ValidateCompleted({third, fourth, tracks, true}) && observe.FreezeSnapshot(fourth),
        "a known next-token pair still resolves after the same projection range changes on later draws");
}

void TestNewFieldWithSameCooccurrenceLayout() {
  camera::Observer observe;
  const auto token = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  observe.AddBuffer(SOURCE.device, VIEW_BUFFER, 256);
  observe.AddBuffer(SOURCE.device, PROJECTION_BUFFER, 128);
  WriteMatrixBuffers(&observe, 0.2f);
  const std::array<camera::Matrix, 2> initial{camera::Matrix{}, View(0.4f)};
  observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 0, sizeof(initial), initial.data());
  observe.BindBuffer(LIST, 1, 0, 2, 11, VIEW_BUFFER, 128, 64);
  observe.BindBuffer(LIST, 1, 0, 2, 6, PROJECTION_BUFFER, 0, sizeof(initial));
  BindMain(&observe, LIST);
  observe.DrawGeometry(LIST);
  const auto projection = Projection(true, false, true);
  observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 0, sizeof(projection), projection.data());
  observe.DrawGeometry(LIST);

  const auto frame = observe.SealFrame(token, Target(1));
  const auto diagnostics = observe.Diagnostics(SOURCE);
  Check(frame && diagnostics.summary_candidates == 2 && diagnostics.deferred_candidates == 2,
        "a new projection field reruns cooccurrence discovery even when both bindings already had view shapes");
}

void TestProjectionCenterRounding() {
  D11Fixture fixture;
  auto& observe = fixture.observer;
  fixture.Capture(1, 0.01f);
  const auto second = fixture.Capture(2, 0.02f);
  const auto third = fixture.Capture(3, 0.24f);
  const auto tracks = Tracks(0.02f, 0.24f, true, false);
  Check(observe.ValidateCompleted({second, third, tracks, true}), "projection center test starts with a validated binding");

  const auto capture = [&observe](uint64_t id, const camera::Matrix& first, const camera::Matrix& last,
                                  const std::array<float, 2>& jitter) {
    const auto token = observe.Activate(SOURCE);
    WriteMatrixBuffers(&observe, 0.31f);
    observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 32, sizeof(first), first.data());
    observe.DrawGeometry(LIST);
    observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 32, sizeof(last), last.data());
    observe.DrawGeometry(LIST);
    auto target = Target(id);
    target.jitter_ndc = jitter;
    return observe.SealFrame(token, target);
  };

  auto first = Projection(true, false, true);
  first[8] = 0x1p-12f;
  auto last = first;
  last[8] = std::nextafter(first[8], 1.f);
  const std::array jitter{0x1p-10f, JITTER[1]};
  const float center = first[8] - jitter[0];
  Check(first[8] != last[8] && center == last[8] - jitter[0], "distinct raw X centers round to the same de-jittered value");
  const auto equivalent = capture(4, first, last, jitter);
  const auto snapshot = equivalent ? observe.FreezeSnapshot(*equivalent) : std::nullopt;
  Check(snapshot && snapshot->projection[8] == center, "equal normalized endpoints preserve the original camera acceptance");

  last[8] = first[8] + 0.0001f;
  const auto changed = capture(5, first, last, jitter);
  Check(changed && !observe.FreezeSnapshot(*changed), "distinguishable normalized centers still reject the pair");

  first[8] = 0.f;
  last = first;
  last[8] = -0.f;
  const auto signed_zero = capture(6, first, last, {0.f, JITTER[1]});
  Check(signed_zero && observe.FreezeSnapshot(*signed_zero), "signed zero centers compare equal after normalization");
}

void TestCandidateSummaryBudget() {
  camera::Observer observe;
  const auto token = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  std::array<camera::Matrix, camera::internal::MAX_CAMERA_SUMMARIES + 1> views;
  for (size_t index = 0; index < views.size(); ++index) {
    views[index] = View(0.01f * static_cast<float>(index + 1));
  }
  observe.AddBuffer(SOURCE.device, VIEW_BUFFER, sizeof(views));
  observe.AddBuffer(SOURCE.device, PROJECTION_BUFFER, sizeof(camera::Matrix));
  const auto projection = Projection(true, false, true);
  observe.Write(SOURCE.device, 0, VIEW_BUFFER, 0, sizeof(views), views.data());
  observe.Write(SOURCE.device, 0, PROJECTION_BUFFER, 0, sizeof(projection), projection.data());
  observe.BindBuffer(LIST, 1, 0, 2, 11, VIEW_BUFFER, 0, sizeof(views));
  observe.BindBuffer(LIST, 1, 0, 2, 6, PROJECTION_BUFFER, 0, sizeof(projection));
  BindMain(&observe, LIST);
  observe.DrawGeometry(LIST);
  Check(!observe.SealFrame(token, Target(1)), "the selected view cannot claim a unique candidate from a truncated summary");
  const auto status = observe.Diagnostics(SOURCE);
  Check(status.draw_states == 1 && status.summary_candidates == camera::internal::MAX_CAMERA_SUMMARIES
            && status.summary_budget_hits == 1 && status.status == camera::CaptureStatus::INCOMPLETE,
        "a one-draw candidate-budget overflow is distinct from a high draw count");
}

void TestUnprovenSecondaryDiagnostics() {
  camera::Observer observe;
  const auto token = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  BindMain(&observe, LIST);
  observe.DrawGeometry(LIST);
  observe.ExecuteSecondary(LIST, 81);
  Check(!observe.SealFrame(token, Target(1)), "an unproven D11 secondary still rejects the frame");
  const auto status = observe.Diagnostics(SOURCE);
  Check(status.status == camera::CaptureStatus::INCOMPLETE && status.draw_state_high_water == 1
            && status.draw_budget_hits == 0 && status.d11_unproven_secondary_executes == 1
            && status.replayed_list_budget_hits == 0,
        "unproven secondary replay is distinguishable from draw and recording caps");
}

void TestReplayedListBudgetDiagnostics() {
  camera::Observer observe;
  const auto token = observe.Activate(SOURCE);
  observe.AddList(LIST, SOURCE.queue, SOURCE.device, ListKind::D11_IMMEDIATE);
  observe.AddList(80, 180, SOURCE.device, ListKind::D11_DEFERRED);
  observe.AddList(81, 181, SOURCE.device, ListKind::D11_FINISHED);
  observe.AddBuffer(SOURCE.device, VIEW_BUFFER, sizeof(camera::Matrix));
  BindMain(&observe, LIST);
  observe.DrawGeometry(LIST);
  const auto view = View(0.25f);
  for (size_t i = 0; i <= camera::internal::MAX_LIST_OPERATIONS; ++i) {
    observe.Write(SOURCE.device, 80, VIEW_BUFFER, 0, sizeof(view), view.data());
  }
  observe.CloseList(80);
  observe.ExecuteSecondary(81, 80);
  Check(observe.ObservedViews(SOURCE, token).size() == 1, "finishing a capped deferred list does not reject an unrelated draw");
  observe.ExecuteSecondary(LIST, 81);
  Check(!observe.SealFrame(token, Target(1)), "executing the capped deferred list still rejects the frame");
  const auto status = observe.Diagnostics(SOURCE);
  Check(status.status == camera::CaptureStatus::INCOMPLETE && status.draw_state_high_water == 1
            && status.draw_budget_hits == 0 && status.d11_unproven_secondary_executes == 0
            && status.replayed_list_budget_hits == 1,
        "a recorded operation cap transfers to the finished list and is counted on actual replay");
  const auto next = observe.Activate(SOURCE);
  observe.DrawGeometry(LIST);
  const auto clean = observe.SealFrame(next, Target(2));
  Check(clean && observe.Diagnostics(SOURCE).replayed_list_budget_hits == 0,
        "the next interval starts with clean failure counters");
}

void TestD12ExecutionAndNativeDepth() {
  camera::Observer observe;
  const auto capture = [&observe](uint64_t sequence, float position, bool execute, bool reset_before_execute,
                                  bool indirect_main = false, bool indirect_shadow = false, bool unordered = false) {
    const auto token = observe.Activate(SOURCE);
    if (sequence == 1) {
      observe.AddList(LIST, 1000, SOURCE.device, ListKind::D12_DIRECT);
      observe.AddList(80, 1001, SOURCE.device, ListKind::D12_DIRECT);
    } else {
      observe.ResetList(LIST);
      observe.ResetList(80);
    }
    const auto view = View(position);
    const auto projection = Projection(false, true, true);
    observe.BindLayout(LIST, ROOT_LAYOUT, 0, 0);
    observe.PushConstants(LIST, 1, ROOT_LAYOUT, 3, 4, 8, view.data());
    observe.PushConstants(LIST, 1, ROOT_LAYOUT, 3, 12, 8, view.data() + 8);
    observe.PushConstants(LIST, 1, ROOT_LAYOUT, 7, 0, 16, projection.data());
    BindMain(&observe, LIST);
    observe.DrawGeometry(LIST);
    if (indirect_main || indirect_shadow) {
      if (indirect_shadow) {
        observe.BindDepth(80, SHADOW_DSV, SHADOW_DEPTH);
        observe.BindViewport(80, SHADOW_VIEW);
      } else {
        BindMain(&observe, 80);
      }
      observe.IndirectCommands(80);
      observe.CloseList(80);
    }
    observe.CloseList(LIST);
    if (reset_before_execute) {
      observe.ResetList(LIST);
    }
    Check(observe.ObservedViews(SOURCE, token).empty(), "D12 registered list and closed recording do not publish before native submit");
    ForeignBatch(&observe, OTHER_QUEUE, 1000);
    if (execute) {
      if (indirect_main || indirect_shadow) {
        NativeBatch(&observe, SOURCE, true, 1000, 1001);
      } else {
        NativeBatch(&observe, SOURCE, true, 1000);
      }
    }
    if (unordered) {
      observe.InvalidateNativeSubmission(SOURCE);
    }
    return observe.SealFrame(token, Target(sequence));
  };

  Check(!capture(1, 0.01f, false, false), "D12 recording/execute on other queue cannot tag target queue");
  const auto first = capture(2, 0.01f, true, false);
  const auto second = capture(3, 0.02f, true, false);
  const auto third = capture(4, 0.24f, true, false);
  Check(first && second && third, "D12 executed viewport selected");
  const auto tracks = Tracks(0.02f, 0.24f, false, true);
  Check(second && third && !observe.ValidateCompleted({*second, *third, tracks, false}), "raw forward depth cannot be treated as near-one");
  Check(second && third && observe.ValidateCompleted({*second, *third, tracks, true}), "raw native samples establish forward-Z and right-hand view");
  const auto baseline = third ? observe.FreezeSnapshot(*third) : std::nullopt;
  const auto fourth = capture(5, 0.31f, true, false);
  const auto latest = fourth ? observe.FreezeSnapshot(*fourth) : std::nullopt;
  Check(latest && baseline && latest->view_binding.recording != baseline->view_binding.recording
            && latest->view_binding.submission != baseline->view_binding.submission,
        "D12 frame reports actual execute and Reset generations");
  Check(latest && latest->view_binding.location.type == camera::BindingType::ROOT_CONSTANTS
            && latest->view_binding.matrix_offset == 16 && latest->projection_binding.location.parameter == 7
            && latest->depth_direction == camera::DepthDirection::FORWARD && latest->forward_sign == -1.f
            && std::abs(latest->far_plane - 100.f) < 0.01f,
        "split D12 root constants preserve bound DWORD ranges and finite clip planes");
  const auto shadow_indirect = capture(6, 0.36f, true, false, false, true);
  Check(shadow_indirect && observe.FreezeSnapshot(*shadow_indirect), "indirect work on an unrelated depth view does not revoke the locked camera");
  observe.RemoveLayout(SOURCE.device, ROOT_LAYOUT);
  Check(shadow_indirect && !observe.FreezeSnapshot(*shadow_indirect), "retiring a root layout revokes its sealed summary");
  const auto main_indirect = capture(7, 0.39f, true, false, true);
  Check(main_indirect && !observe.FreezeSnapshot(*main_indirect) && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::INCOMPLETE,
        "unknown indirect work revokes an already locked camera from an earlier direct draw on the main view");
  Check(!capture(8, 0.47f, true, false, false, false, true) && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::INCOMPLETE,
        "an unordered native submission invalidates previously observed draws in its observation interval");
  Check(!capture(9, 0.50f, true, true), "D12 Reset discards earlier draw and root values before execute");
}

#if defined(NR_NEXUS_DEV_CONTROL)
void TestD12DepthSubmitDiagnostics() {
  camera::Observer observe;
  auto token = observe.Activate(SOURCE, false);
  constexpr uint64_t color = 2000;
  for (uint64_t i = 0; i < 4; ++i) observe.AddList(LIST + i, 1000 + i, SOURCE.device, ListKind::D12_DIRECT);
  auto target = Target(1);
  target.viewport = {.width = 1280.f, .height = 720.f};
  auto owner = std::shared_ptr<void>(reinterpret_cast<void*>(MAIN_DEPTH), [](void*) {});
  const auto draw = [&](uint64_t list) {
    observe.BindViewport(list, target.viewport);
    observe.BindDepth(list, MAIN_DSV, MAIN_DEPTH, owner);
    observe.DrawGeometry(list);
  };
  draw(LIST);
  observe.BindDepth(LIST, SHADOW_DSV, SHADOW_DEPTH);
  observe.IndirectCommands(LIST);
  observe.CloseList(LIST);
  NativeBatch(&observe, SOURCE, true, 1000);
  const auto previous = observe.SealFrame(token, target);
  const auto before = observe.Diagnostics(SOURCE).native_lists.impact;
  Check(previous && before.indirect && std::string_view(before.indirect) == "none" && !before.foreign_unproven,
        "an unrelated indirect depth does not affect the selected view");
  if (!previous) return;

  token = observe.Activate(SOURCE, false);
  const std::array<uintptr_t, 1> buffers{color};
  Check(observe.ArmDepth(token, *previous, 12, buffers), "watch the previous view for native submit diagnostics");
  for (uint64_t i = 0; i < 4; ++i) observe.ResetList(LIST + i);
  // Record the barrier first. The single-list predicate rejects it at once.
  std::array<D3D12_RESOURCE_BARRIER, 3> barriers{};
  for (auto& barrier : barriers) {
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {reinterpret_cast<ID3D12Resource*>(MAIN_DEPTH), 0,
                          D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_READ};
  }
  barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_DEPTH_READ;
  barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  barriers[2].Transition.Subresource = 1;
  observe.DepthBarriers(1002, barriers);
  observe.DepthBarriers(1003, barriers);  // Closed but never submitted.
  draw(LIST + 1);
  observe.DepthTargets(LIST + 1, MAIN_DEPTH, MAIN_DSV, color, 1280, 720);
  observe.DepthDraw(1001, true);
  observe.IndirectCommands(LIST + 1);
  observe.DepthClearView(LIST, MAIN_DEPTH, MAIN_DSV);
  observe.DepthClear(1000, MAIN_DSV, false);
  for (uint64_t i = 0; i < 4; ++i) observe.CloseList(LIST + i);
  NativeBatch(&observe, SOURCE, true, 1000);
  NativeBatch(&observe, SOURCE, true, 1001, 1002);
  ForeignBatch(&observe, OTHER_QUEUE, 1003);
  target.frame.sequence = 2;
  observe.SealFrame(token, target);
  const auto armed = observe.Diagnostics(SOURCE).armed;
  const auto& queue = armed.queue;
  Check(armed.same_surface && armed.impact.indirect && std::string_view(armed.impact.indirect) == "depth"
            && armed.foreign && !armed.impact.foreign_unproven && !armed.producer,
        "a known foreign recording is distinct from lost provenance");
  Check(queue.lists == 3 && !queue.unobserved && queue.last_lists == std::array<uint32_t, 3>{1, 2, 3}
            && queue.events.clears == 1 && queue.events.last_clear == 1 && queue.events.draws == 1
            && queue.events.color == 1 && queue.events.backbuffer == 1
            && queue.events.transitions == 2 && queue.events.last_after == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        "only the watched queue contributes and its last transition excludes stencil");

  token = observe.Activate(SOURCE, false);
  observe.ResetList(LIST);
  observe.IndirectCommands(LIST);
  draw(LIST);
  observe.CloseList(LIST);
  NativeBatch(&observe, SOURCE, true, 1000);
  ForeignBatch(&observe, OTHER_QUEUE, 9999);
  target.frame.sequence = 3;
  observe.SealFrame(token, target);
  const auto after = observe.Diagnostics(SOURCE);
  Check(after.status == camera::CaptureStatus::INCOMPLETE && after.native_lists.impact.foreign_unproven
            && after.native_lists.impact.indirect && std::string_view(after.native_lists.impact.indirect) == "unknown"
            && !after.armed.queue.lists, "unknown depth and unknown foreign submission are independent of the previous watch");
}

void TestD12DepthDiagnostics() {
  camera::Observer observe;
  const auto capture = [&](uint64_t sequence, bool incomplete, uint64_t other_depth) {
    const auto token = observe.Activate(SOURCE, false);
    if (sequence == 1) observe.AddList(LIST, 1000, SOURCE.device, ListKind::D12_DIRECT);
    else observe.ResetList(LIST);
    observe.BindViewport(LIST, MAIN_VIEW);
    observe.BindDepth(LIST, MAIN_DSV, MAIN_DEPTH, {}, {}, {DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_TYPELESS, 1920, 1080});
    observe.DrawGeometry(LIST);
    observe.BindDepth(LIST, ALT_DSV, other_depth, {}, {}, {DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_TYPELESS, 1920, 1080});
    observe.DrawGeometry(LIST);
    observe.BindViewport(LIST, SHADOW_VIEW);
    observe.BindDepth(LIST, SHADOW_DSV, SHADOW_DEPTH, {}, {}, {DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24G8_TYPELESS, 1024, 1024});
    observe.DrawGeometry(LIST);
    observe.CloseList(LIST);
    if (incomplete) NativeBatch(&observe, SOURCE, true, 1001);
    NativeBatch(&observe, SOURCE, true, 1000);
    Check(!observe.SealFrame(token, Target(sequence)), "diagnostics cannot make ambiguous or incomplete depth valid");
    return observe.Diagnostics(SOURCE);
  };
  const auto invalid = capture(1, true, ALT_DEPTH);
  Check(invalid.status == camera::CaptureStatus::INCOMPLETE && !invalid.matching_views && !invalid.summary_surfaces
            && invalid.native_lists.views[0].layout.width == 1920 && !invalid.native_lists.views[0].states
            && invalid.native_lists.views[1].layout.format == DXGI_FORMAT_D24_UNORM_S8_UINT,
        "first and last direct samples survive early rejection without claiming matches");
  const auto ambiguous = capture(2, false, ALT_DEPTH);
  Check(ambiguous.status == camera::CaptureStatus::AMBIGUOUS_DEPTH && ambiguous.matching_views == 2
            && !ambiguous.native_lists.same_resource && ambiguous.native_lists.views[0].states == 1
            && ambiguous.native_lists.views[1].viewport == MAIN_VIEW && ambiguous.native_lists.views[1].layout.resource_format == DXGI_FORMAT_R32_TYPELESS,
        "matched views override the unrelated last draw and retain their allocation description");
  Check(capture(3, false, MAIN_DEPTH).native_lists.same_resource, "two DSVs can refer to one depth allocation");
}
#endif

void TestD12FiniteBufferProvenance() {
  camera::Observer observe;
  const auto capture = [&observe](uint64_t sequence, float position, bool finite_range, bool same_queue,
                                  bool reverse_order = false, bool write_current = true, bool private_immediate = false) {
    const auto token = observe.Activate(SOURCE);
    if (sequence == 1) {
      observe.AddList(LIST, 1000, SOURCE.device, ListKind::D12_DIRECT);
      observe.AddList(80, 1001, SOURCE.device, ListKind::D12_OTHER);
      observe.AddList(81, 1002, SOURCE.device, ListKind::D12_OTHER);
      observe.AddBuffer(SOURCE.device, VIEW_BUFFER, 256);
      observe.AddBuffer(SOURCE.device, PROJECTION_BUFFER, 128);
    } else {
      observe.ResetList(LIST);
      observe.ResetList(80);
      observe.ResetList(81);
    }
    const auto write_list = (same_queue && !reverse_order ? LIST : 80);
    if (write_current) {
      WriteMatrixBuffers(&observe, position, write_list);
    }
    if (!same_queue) {
      observe.CloseList(80);
      ForeignBatch(&observe, OTHER_QUEUE, 1001);
    }
    if (reverse_order) {
      WriteMatrixBuffers(&observe, 0.73f, 81);
      observe.CloseList(80);
      observe.CloseList(81);
    }
    observe.BindLayout(LIST, ROOT_LAYOUT, 0, 0);
    observe.BindBuffer(LIST, 1, ROOT_LAYOUT, 2, 0, VIEW_BUFFER, 128, finite_range ? 128 : UINT64_MAX);
    observe.BindBuffer(LIST, 1, ROOT_LAYOUT, 6, 0, PROJECTION_BUFFER, 32, finite_range ? 64 : UINT64_MAX);
    BindMain(&observe, LIST);
    observe.DrawGeometry(LIST);
    observe.CloseList(LIST);
    if (reverse_order) {
      NativeBatch(&observe, SOURCE, true, 1002, 1001, 1000);
    } else {
      NativeBatch(&observe, SOURCE, true, 1000);
    }
    if (private_immediate) {
      NativeBatch(&observe, SOURCE, true, 1003);
    }
    return observe.SealFrame(token, Target(sequence));
  };
  const auto first = capture(1, 0.01f, true, true);
  const auto second = capture(2, 0.02f, true, true);
  const auto third = capture(3, 0.24f, true, true);
  const auto tracks = Tracks(0.02f, 0.24f, true, false);
  Check(first && second && third && observe.ValidateCompleted({*second, *third, tracks, true}),
        "explicit CPU update and finite CBV on the same D12 queue can establish provenance");
  const auto ordered = capture(4, 0.31f, true, true, true);
  const auto snapshot = ordered ? observe.FreezeSnapshot(*ordered) : std::nullopt;
  Check(snapshot && snapshot->view == View(0.31f), "native B-A-draw submission wins over A-B recording order");
  observe.AddList(82, 1003, SOURCE.device, ListKind::D12_OTHER);
  observe.CloseList(82);
  ForeignBatch(&observe, OTHER_QUEUE, 1003);
  Check(ordered && observe.FreezeSnapshot(*ordered), "closed neutral foreign list preserves old byte provenance");
  observe.ResetList(82);
  observe.Write(SOURCE.device, 82, VIEW_BUFFER, 208, 16, nullptr);
  observe.CloseList(82);
  ForeignBatch(&observe, OTHER_QUEUE, 1003);
  Check(ordered && observe.FreezeSnapshot(*ordered), "foreign writes within a bound range but outside the matrix preserve the snapshot");
  observe.ResetList(82);
  observe.Write(SOURCE.device, 82, VIEW_BUFFER, 144, 16, nullptr);
  observe.CloseList(82);
  ForeignBatch(&observe, OTHER_QUEUE, 1003);
  Check(ordered && !observe.FreezeSnapshot(*ordered), "foreign buffer overwrite revokes a sealed snapshot");
  const auto stale = capture(5, 0.35f, true, true, false, false);
  Check(stale && !observe.FreezeSnapshot(*stale), "the next direct draw cannot reuse a foreign-overwritten buffer version");
  const auto recovered = capture(6, 0.36f, true, true);
  Check(recovered && observe.FreezeSnapshot(*recovered), "a fresh legal local update restores the locked camera");

  ForeignBatch(&observe, {.device = 999, .queue = 88}, 2000);
  Check(recovered && observe.FreezeSnapshot(*recovered), "unknown lists on a different device leave this camera alone");
  ForeignBatch(&observe, OTHER_QUEUE, 2000);
  Check(recovered && !observe.FreezeSnapshot(*recovered), "unknown foreign list revokes the latest sealed same-device frame");

  observe.ResetList(82);
  observe.RegisterPrivateImmediateList(SOURCE, 82, 1003);
  const auto private_submit = capture(7, 0.38f, true, true, false, true, true);
  Check(private_submit && observe.FreezeSnapshot(*private_submit), "registered SDK private immediate list needs no Close event");
  ForeignBatch(&observe, OTHER_QUEUE, 1003);
  Check(private_submit && !observe.FreezeSnapshot(*private_submit), "private registration cannot exempt a different native queue");

  const auto unknown_range = capture(8, 0.40f, false, true);
  Check(unknown_range && !observe.FreezeSnapshot(*unknown_range), "native D12 root CBV with unproven extent does not prove bytes");
  const auto cross_queue = capture(9, 0.42f, true, false);
  Check(cross_queue && !observe.FreezeSnapshot(*cross_queue), "D12 buffer from another queue without ordering proof is rejected");

  const auto token = observe.Activate(SOURCE);
  const auto redraw = [&observe] {
    observe.ResetList(LIST);
    WriteMatrixBuffers(&observe, 0.45f, LIST);
    observe.BindLayout(LIST, ROOT_LAYOUT, 0, 0);
    observe.BindBuffer(LIST, 1, ROOT_LAYOUT, 2, 0, VIEW_BUFFER, 128, 128);
    observe.BindBuffer(LIST, 1, ROOT_LAYOUT, 6, 0, PROJECTION_BUFFER, 32, 64);
    BindMain(&observe, LIST);
    observe.DrawGeometry(LIST);
    observe.CloseList(LIST);
    NativeBatch(&observe, SOURCE, true, 1000);
  };
  redraw();
  observe.ResetList(81);
  observe.Write(SOURCE.device, 81, VIEW_BUFFER, 144, 16, nullptr);
  observe.CloseList(81);
  ForeignBatch(&observe, OTHER_QUEUE, 1002);
  redraw();
  const auto invalidated = observe.SealFrame(token, Target(10));
  Check(invalidated && !observe.FreezeSnapshot(*invalidated),
        "a same-value local rewrite cannot revive a foreign-invalidated candidate in the same token");
}

constexpr camera::DepthSubresource D12_DEPTH_SUBRESOURCE{
    .format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
    .dimension = static_cast<uint32_t>(reshade::api::resource_view_type::texture_2d),
    .dx12 = true};

void TestD12DepthViewAliases() {
  constexpr uint64_t native = 1000;
  camera::Observer observe;
  uint64_t sequence = 0;
  const auto capture = [&](const std::optional<camera::DepthSubresource>& alias, uint64_t resource = MAIN_DEPTH,
                           uint64_t view = ALT_DSV, bool retire = false) {
    const auto token = observe.Activate(SOURCE, false);
    if (++sequence == 1) {
      observe.AddList(LIST, native, SOURCE.device, ListKind::D12_DIRECT);
    } else {
      observe.ResetList(LIST);
    }
    observe.BindViewport(LIST, MAIN_VIEW);
    observe.BindDepth(LIST, MAIN_DSV, MAIN_DEPTH, {}, D12_DEPTH_SUBRESOURCE);
    observe.DrawGeometry(LIST);
    observe.BindDepth(LIST, view, resource, {}, alias);
    observe.DrawGeometry(LIST);
    observe.CloseList(LIST);
    if (retire) {
      observe.RemoveDepthView(SOURCE.device, ALT_DSV);
    }
    NativeBatch(&observe, SOURCE, true, native);
    return observe.SealFrame(token, Target(sequence));
  };
  const auto same = capture(D12_DEPTH_SUBRESOURCE);
  const auto diagnostics = observe.Diagnostics(SOURCE);
  Check(same && same->surface.depth_view == MAIN_DSV
            && diagnostics.matching_views == 1 && diagnostics.summary_surfaces == 1 && diagnostics.draw_states == 2,
        "two D12 DSVs over the same D32S8 subresource and viewport are one observed surface");
  const auto ambiguous = [&](const std::optional<camera::DepthSubresource>& alias, uint64_t resource = MAIN_DEPTH,
                             uint64_t view = ALT_DSV) {
    return !capture(alias, resource, view)
           && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::AMBIGUOUS_DEPTH;
  };
  Check(ambiguous(std::nullopt), "missing D12 DSV declaration cannot establish an alias");
  Check(ambiguous(D12_DEPTH_SUBRESOURCE, ALT_DEPTH), "matching D12 DSV declarations on separate allocations stay distinct");
  auto distinct = D12_DEPTH_SUBRESOURCE;
  distinct.mip = 1;
  Check(ambiguous(distinct), "matching allocation and viewport cannot merge different D12 mips");
  Check(ambiguous(distinct, MAIN_DEPTH, MAIN_DSV), "reusing a CPU DSV slot with another mip cannot merge its draws");
  distinct = D12_DEPTH_SUBRESOURCE;
  distinct.dimension = static_cast<uint32_t>(reshade::api::resource_view_type::texture_2d_array);
  distinct.first_slice = 1;
  Check(ambiguous(distinct), "different D12 DSV slice declarations stay distinct");
  distinct = D12_DEPTH_SUBRESOURCE;
  distinct.format = DXGI_FORMAT_D32_FLOAT;
  Check(ambiguous(distinct), "different D12 DSV formats stay distinct");
  Check(!capture(D12_DEPTH_SUBRESOURCE, MAIN_DEPTH, ALT_DSV, true)
            && observe.Diagnostics(SOURCE).status == camera::CaptureStatus::INCOMPLETE,
        "retiring a recorded D12 alias before submission cannot leave a partial observation eligible");
}

void TestD12BorrowWatch() {
  camera::Observer observe;
  constexpr uintptr_t NATIVE = 1300, OUTPUT = 2400;
  constexpr std::array<uintptr_t, 2> BUFFERS{OUTPUT, OUTPUT + 2};
  constexpr camera::Viewport FULL{.width = 1280.f, .height = 720.f};
  const auto identity = [](uintptr_t id) { return std::shared_ptr<void>(reinterpret_cast<void*>(id), [](void*) {}); };
  const auto main_depth = identity(MAIN_DEPTH);
  const auto other_depth = identity(ALT_DEPTH);
  camera::FrameTarget frame{.source = SOURCE, .frame = {.epoch = 7, .sequence = 1}, .viewport = FULL};
  auto token = observe.Activate(SOURCE, false);
  observe.AddList(LIST, NATIVE, SOURCE.device, ListKind::D12_DIRECT);
  const auto draw = [&](bool changed, bool reversed, uint32_t draws, uint64_t color, bool readable,
                        std::span<const uint64_t> outputs = {}, uint8_t slots = 0) {
    const auto resource = changed ? ALT_DEPTH : MAIN_DEPTH;
    observe.BindViewport(LIST, FULL);
    observe.BindDepth(LIST, MAIN_DSV, resource, changed ? other_depth : main_depth, D12_DEPTH_SUBRESOURCE);
    if (outputs.empty()) {
      observe.DepthTargets(LIST, resource, MAIN_DSV, color, 1280, 720, 0, {}, D12_DEPTH_SUBRESOURCE);
      observe.DepthPipeline(LIST, reversed);
    } else {
      observe.DepthPipeline(LIST, {}, reversed, slots);
      observe.DepthTargets(LIST, resource, MAIN_DSV, 0, 0, 0, 0, {}, D12_DEPTH_SUBRESOURCE, outputs);
    }
    observe.DepthScissor(LIST, 1280, 720);
    observe.DepthClearView(LIST, resource, MAIN_DSV);
    observe.DepthClear(NATIVE, MAIN_DSV, reversed);
    for (uint32_t i = 0; i < draws; ++i) {
      observe.DrawGeometry(LIST);
      observe.DepthDraw(NATIVE, true);
    }
    if (readable) {
      D3D12_RESOURCE_BARRIER barrier{};
      barrier.Transition = {reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(resource)),
                            D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
      observe.DepthBarriers(NATIVE, {&barrier, 1});
    }
  };
  const auto seal = [&](camera::VelocityTarget* motion = nullptr) {
    observe.CloseList(LIST);
    NativeBatch(&observe, SOURCE, true, NATIVE);
    return observe.SealFrame(token, frame, motion);
  };
  draw(false, false, 1, OUTPUT, true);
  const auto initial = seal();
  Check(initial && !observe.BorrowDepth(*initial, 9, OUTPUT), "new depth identity alone is not current evidence");
  if (!initial) return;
  const auto begin = [&](bool motion = false) {
    token = observe.Activate(SOURCE, false);
    ++frame.frame.sequence;
    if (frame.frame.sequence > 2) {
      Check(!observe.ArmDepth(token, *initial, 9, BUFFERS), "stale view cannot arm an ordinary private copy");
    }
    Check(observe.WatchDepth(token, SOURCE, frame.frame, initial->surface, 9, BUFFERS), "watch one pinned DX12 allocation");
    if (motion) Check(observe.WatchVelocity(token, SOURCE, BUFFERS), "independent velocity watch with a DSV");
    observe.ResetList(LIST);
  };
  begin();
  draw(false, false, 1, OUTPUT + 1, true);
  const auto offscreen = seal();
  Check(offscreen && !observe.BorrowDepth(*offscreen, 9, OUTPUT), "one unrelated draw cannot establish scene depth");
  const auto mrt = [&](uintptr_t display, bool swapped, uint8_t slots, bool motion) {
    begin(motion);
    const camera::VelocityTarget rg{identity(OUTPUT + 1), DXGI_FORMAT_R16G16_FLOAT, 1280, 720};
    if (motion) observe.BindVelocity(LIST, {&rg, 1});
    std::array<uint64_t, 2> outputs{display, OUTPUT + 1};
    if (swapped) std::swap(outputs[0], outputs[1]);
    draw(false, true, 1, 0, true, outputs, slots);
    if (motion) {
      D3D12_RESOURCE_BARRIER barrier{};
      barrier.Transition = {static_cast<ID3D12Resource*>(rg.owner.get()), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
      observe.DepthBarriers(NATIVE, {&barrier, 1});
    }
    if (motion) {
      // The Bridge uses NativeSubmit for both the game and its async queue.
      observe.AddList(LIST + 1, NATIVE + 1, SOURCE.device, ListKind::D12_COMPUTE);
      observe.ResetList(LIST + 1);
      const D3D12_RESOURCE_BARRIER wildcard{.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING};
      observe.DepthBarriers(NATIVE + 1, {&wildcard, 1});
      observe.CloseList(LIST + 1);
      NativeBatch(&observe, OTHER_QUEUE, false, NATIVE + 1);
    }
    camera::VelocityTarget candidate;
    const auto current = seal(&candidate);
    Check(current.has_value(), "the MRT depth draw was submitted");
    Check(motion ? candidate.owner == rg.owner && candidate.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                 : !candidate.owner, "RG submission is independent of the displayed RGB slot");
    const auto depth = current ? observe.BorrowDepth(*current, 9, OUTPUT) : std::nullopt;
    return depth && depth->frame == frame.frame && depth->reversed && observe.CurrentBorrow(*depth);
  };
  Check(mrt(OUTPUT, false, 3, true), "one submitted display + RG draw delivers both M and reversed D");
  Check(!mrt(OUTPUT, false, 2, true), "the bound but masked display slot does not identify D");
  Check(!mrt(OUTPUT + 2, false, 3, true), "writing another watched back buffer does not identify this display");
  Check(mrt(OUTPUT, true, 2, false), "the display can be in RTV1 even without velocity observation");
  begin();
  draw(false, false, 1, OUTPUT, true);
  const auto first = seal();
  Check(first.has_value(), "first watched frame");
  if (!first) return;
  const auto borrowed = observe.BorrowDepth(*first, 9, OUTPUT);
  Check(borrowed && !borrowed->reversed && observe.CurrentBorrow(*borrowed), "first readable forward depth");
  if (!borrowed) return;
  for (int i = 0; i < 3; ++i) {
    begin();
    Check(!seal() && !observe.CurrentBorrow(*borrowed) && !observe.BorrowDepth(*first, 9, OUTPUT),
          "no depth or previous receipt in a color-only gap");
  }
  begin();
  draw(false, true, 1, OUTPUT, true);
  const auto resumed = seal();
  Check(resumed.has_value(), "first submitted frame after the gap");
  if (!resumed) return;
  const auto recovered = observe.BorrowDepth(*resumed, 9, OUTPUT);
  Check(recovered && recovered->frame == frame.frame && recovered->generation == 9 && recovered->reversed
            && recovered->token != borrowed->token && observe.CurrentBorrow(*recovered), "resume with current evidence only");
  begin();
  draw(false, true, 1, OUTPUT, false);
  const auto unreadable = seal();
  Check(unreadable && !observe.BorrowDepth(*unreadable, 9, OUTPUT), "never reuse the last readable state");
  begin();
  draw(false, true, ::scene_feed::live_policy::kMinSceneDraws, OUTPUT + 1, true);
  const auto workload = seal();
  Check(workload && observe.BorrowDepth(*workload, 9, OUTPUT), "the normal offscreen picker remains available");
  begin();
  Check(observe.WatchVelocity(token, SOURCE, BUFFERS, true), "request local scene motion");
  observe.BindLayout(LIST, ROOT_LAYOUT, 0, 0);
  observe.BindBuffer(LIST, 1, ROOT_LAYOUT, 2, 0, 0x4000, 256, UINT64_MAX);
  observe.CameraHeap(NATIVE, 0x1000, 0x2000, 64);
  observe.BindLayout(LIST, ROOT_LAYOUT, 3, 1, false, 0x2080);
  draw(false, true, 3, OUTPUT, true);
  observe.BindBuffer(LIST, 1, ROOT_LAYOUT, 2, 0, 0x6000, 512, UINT64_MAX);
  observe.CameraHeap(NATIVE, 0x3000, 0x5000, 12);
  const auto uploaded = seal();
  const auto proof = uploaded ? observe.BorrowDepth(*uploaded, 9, OUTPUT) : std::nullopt;
  Check(proof.has_value(), "camera binding observation preserves readable depth");
  if (proof) {
    const auto places = observe.CameraUploads(*proof);
    Check(places.size() == 2 && places[0].buffer == 0x4000 && places[0].offset == 256 && places[0].draws == 3
              && places[1].buffer == 0x1000 && places[1].offset == 128 && places[1].descriptors == 64 && places[1].draws == 3,
          "camera uses the root CBV and graphics table of submitted draws, not later rebindings");
  }

  // The cross-API DX12 source uploads adjacent V and P at VS b1. A missing
  // DWORD here is zero in the real matrix, but must not be manufactured.
  constexpr camera::Matrix view{1, 0, 0, .5f, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  constexpr camera::Matrix projection{
      .5625f, 0, .5f / 1280, 0, 0, 1, 0, 0, 0, 0, -.1f, .9f, 0, 0, 1, 0};
  const auto roots = [&](bool complete) {
    observe.BindLayout(LIST, ROOT_LAYOUT, 0, 0, true);
    observe.PushConstants(LIST, 1, ROOT_LAYOUT, 3, 0, complete ? 8 : 7, view.data());
    observe.PushConstants(LIST, 1, ROOT_LAYOUT, 3, 8, 8, view.data() + 8);
    observe.PushConstants(LIST, 1, ROOT_LAYOUT, 3, 16, 16, projection.data());
  };
  std::array<double, 16> matrix{};
  const std::array<double, 16> missing{};
  std::array<float, 2> offset{};
  camera::ProjectionInfo lens;
  const auto borrow = [&] {
    const auto current = seal();
    const auto source = current ? observe.BorrowDepth(*current, 9, OUTPUT, &matrix, &offset, &lens) : std::nullopt;
    return source && source->reversed && observe.CurrentBorrow(*source);
  };
  begin();
  roots(true);
  draw(false, true, 1, OUTPUT, true);
  const float later = 1.f;
  observe.PushConstants(LIST, 1, ROOT_LAYOUT, 3, 3, 1, &later);
  Check(borrow() && matrix[2] == 0 && matrix[3] == .28125 && matrix[10] == -.1f && matrix[11] == .9f
            && matrix[14] == 1 && std::abs(offset[0] - .25f) < 1.e-5f && offset[1] == 0.f,
        "submitted root camera retains its pixel offset separately from the unjittered transform");
  Check(lens.x == .5625f && lens.y == 1.f && !lens.turn_only, "preserve the actual projection scales");
  renodx::addons::dlss5::bridge::CameraHistory history;
  float relative[11]{}, turn[3]{};
  history.Advance({matrix}, true, 1, 0, relative);
  begin();
  roots(true);
  // A projection matrix alone can have the same coefficients as an
  // identity view at the origin. Give the observer a real yaw instead.
  const float c = std::cos(.1f), s = std::sin(.1f);
  const camera::Matrix rotation{c, 0, s, 0, 0, 1, 0, 0, -s, 0, c, 0, 0, 0, 0, 1};
  observe.PushConstants(LIST, 1, ROOT_LAYOUT, 3, 0, 16, rotation.data());
  draw(false, true, 1, OUTPUT, true);
  Check(borrow() && lens.turn_only && lens.y == 1.f, "rotation-only draw still supplies the lens");
  Check(!history.Advance({matrix}, true, 2, 1, relative, lens.turn_only, turn) && history.turn_known
            && std::abs(std::abs(turn[1]) - .1f) < 1.e-5f, "retain the measured turn without inventing translation");
  constexpr std::array<double, 16> shader_pose{.5625, 0, 0, 2, 0, 1, 0, 0, 0, 0, -.1, .9, 0, 0, 1, 0};
  ::scene_feed::live_policy::CameraOffsets offsets;
  const auto shader = [&](uint32_t width, uint32_t height, auto use) {
    Check(width == 1280 && height == 720 && observe.RecordedDepthDirection(NATIVE, MAIN_DEPTH).value_or(false),
          "VS upload reads the active viewport outside of the observer lock");
    use(shader_pose, true, .125f, 0.f);
  };
  const auto unexpected = [](uint32_t, uint32_t, auto) { Check(false, "unexpected VS upload"); };
  begin();
  roots(true);
  draw(false, true, 1, OUTPUT, true);
  observe.KnownCamera(NATIVE, ALT_DEPTH, unexpected);
  observe.KnownCamera(NATIVE, MAIN_DEPTH, shader);
  observe.KnownCamera(NATIVE, MAIN_DEPTH, unexpected);
  Check(borrow() && matrix == shader_pose && offset[0] == .125f && offset[1] == 0
            && camera::ProjectionJitter(offsets, lens.phase, offset),
        "submitted VS upload takes priority over root search only on the bound DSV");
  begin();
  draw(false, true, 1, OUTPUT, true);
  observe.KnownCamera(NATIVE, MAIN_DEPTH, [&](uint32_t, uint32_t, auto use) { use(shader_pose, false, 0.f, 0.f); });
  Check(borrow() && matrix == shader_pose && !camera::ProjectionJitter(offsets, lens.phase, offset),
        "VS pose survives unavailable phase without claiming zero jitter");
  begin();
  roots(true);
  draw(false, true, 3, OUTPUT, false);
  observe.KnownCamera(NATIVE, MAIN_DEPTH, shader);
  observe.CloseList(LIST);
  NativeBatch(&observe, SOURCE, true, NATIVE);
  observe.ResetList(LIST);
  roots(false);
  draw(false, true, 1, OUTPUT, true);
  Check(borrow() && matrix == missing, "second submitted clear cuts root and VS cameras, incomplete roots preserve D");
  begin();
  roots(true);
  observe.BindLayout(LIST, ROOT_LAYOUT + 1, 0, 0, true);
  draw(false, true, 1, OUTPUT, true);
  Check(borrow() && matrix == missing, "root layout replacement stops old values reaching the next draw");
  begin();
  draw(false, true, 1, OUTPUT, true);
  roots(true);
  observe.DepthDraw(NATIVE, false);
  Check(borrow() && matrix == missing, "a predicated draw cannot supply the camera for a prior depth write");
  begin();
  draw(true, true, 1, OUTPUT, true);
  const auto changed = seal();
  Check(changed && !observe.BorrowDepth(*changed, 9, OUTPUT) && !observe.BorrowDepth(*changed, 10, OUTPUT),
        "replacement allocation needs its own observed writes");
}

struct SceneRule {
  static inline uint64_t layout;
  static inline db::Recipe recipe;
  static inline unsigned lookups, reports, contradictions, proofs;
  static inline std::string_view method;

  static void Start(std::string_view name) {
    layout = 0;
    lookups = reports = contradictions = proofs = 0;
    method = name;
    db::exchange = +[](uint32_t, const db::Key* key, db::Evidence event, const db::Recipe* data, db::Reading* out) noexcept {
      if (key->api != db::Api::DX12 || method != key->method) return;
      if (event == db::Evidence::LOOKUP) {
        ++lookups;
        if (layout == key->layout) {
          out->state = db::State::CONFIRMED;
          out->recipe = recipe;
        }
      } else if (event == db::Evidence::CONTRADICTION) {
        ++contradictions;
      } else {
        ++reports;
        if (event == db::Evidence::PROVEN) ++proofs;
        layout = key->layout;
        recipe = *data;
      }
    };
  }
};

void TestDirectedRoots() {
  using camera::internal::DepthRoots;
  SceneRule::Start("camera.vs.root");
  const auto make_root = [](float x) {
    const camera::Matrix view{1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    constexpr camera::Matrix projection{
        .5625f, 0, .5f / 1280, 0, 0, 1, 0, 0, 0, 0, -.1f, .9f, 0, 0, 1, 0};
    auto result = std::make_shared<camera::internal::Bytes>();
    result->data.resize(camera::internal::ROOT_CONSTANT_BYTES);
    std::memcpy(result->data.data(), view.data(), sizeof(view));
    std::memcpy(result->data.data() + sizeof(view), projection.data(), sizeof(projection));
    result->known.resize(result->data.size());
    std::fill_n(result->known.begin(), sizeof(view) + sizeof(projection), 1);
    return result;
  };
  DepthRoots roots;
  roots.runs = {{.layout = 30, .parameter = 1, .best = 2, .bytes = make_root(1.f)},
                {.layout = 30, .parameter = 3, .best = 5, .bytes = make_root(.5f)}};
  DepthRoots::Site cold, confirmed;
  camera::ProjectionPlace place;
  uint64_t sequence = 0;
  const auto read = [&](DepthRoots::Site& site) {
    return roots.Projection(site, {1, ++sequence}, 1280, 720, nullptr, nullptr, &place);
  };
  Check(read(cold)[3] == .28125 && place.parameter == 3 && SceneRule::reports == 1,
        "root camera discovery records only the winning matrix location");
  Check(read(cold)[3] == .28125 && !SceneRule::proofs, "a static camera shape is only a location");
  roots.runs[1].bytes = make_root(.25f);
  ++sequence;
  Check(read(cold)[3] == .140625 && !SceneRule::proofs, "camera motion across a gap is not a proof");
  roots.runs[1].bytes = make_root(.5f);
  Check(read(cold)[3] == .28125 && SceneRule::proofs == 1, "adjacent unjittered motion corroborates the location");
  roots.runs[0].best = 6;
  roots.runs[1].layout = 77;
  roots.runs[1].bytes = make_root(.25f);
  Check(read(confirmed)[3] == .140625 && place.parameter == 3 && place.layout == 77,
        "direct root uses the current layout generation and the current matrix");
  roots.runs[1].bytes = make_root(.5f);
  Check(read(confirmed)[3] == .28125 && SceneRule::lookups == 2 && SceneRule::reports == 2,
        "stable root does not repeat knowledge lookup or learning");
  auto broken = make_root(.5f);
  broken->known[sizeof(float) * 7] = 0;
  roots.runs[1].bytes = broken;
  Check(read(confirmed)[3] == .5625 && place.parameter == 1 && !SceneRule::contradictions,
        "missing root DWORDs resume camera discovery without downgrading the prior layout");
  db::exchange = nullptr;
}

void TestD12SceneAlternates() {
  camera::Observer observe;
  constexpr uintptr_t OUTPUT = 5700, NATIVE = 5800, DEPTH = 5900, MOTION = 6000;
  constexpr camera::Viewport area{.width = 1280, .height = 720};
  const auto hold = [](uintptr_t id) { return std::shared_ptr<void>(reinterpret_cast<void*>(id), [](void*) {}); };
  const std::array<uintptr_t, 1> buffers{OUTPUT};
  const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = 1280,
      .Height = 720, .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_R32_TYPELESS,
      .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
  const camera::DepthSubresource dsv{.format = DXGI_FORMAT_D32_FLOAT, .dx12 = true};
  camera::FrameTarget target{.source = SOURCE, .frame = {.epoch = 17}, .viewport = area};
  camera::VelocityTarget motion;
  camera::SceneAlternates fields;
  bool same_direction = false;
  bool tied = false, unsubmitted = false;
  uintptr_t hint = 0;
  const auto frame = [&](bool want_motion, bool want_depth, uintptr_t overwrite = 0) {
    const auto token = observe.Activate(SOURCE, false);
    ++target.frame.sequence;
    Check(observe.WatchVelocity(token, SOURCE, buffers, true, want_depth, want_motion),
          "one opt-in interval covers the requested attachments");
    if (target.frame.sequence == 1) observe.AddList(LIST, NATIVE, SOURCE.device, ListKind::D12_DIRECT);
    observe.ResetList(LIST);
    observe.BindViewport(LIST, area);
    for (uintptr_t i = 0; i < 2; ++i) {
      const camera::VelocityTarget rg{hold(MOTION + i), DXGI_FORMAT_R16G16_FLOAT, 1280, 720};
      if (want_motion) observe.BindVelocity(LIST, {&rg, 1});
      if (want_depth) {
        observe.BindDepth(LIST, DEPTH + i + 10, DEPTH + i, hold(DEPTH + i), dsv,
#if defined(NR_NEXUS_DEV_CONTROL)
                          {},
#endif
                          &desc);
        observe.DepthPipeline(LIST, {}, i && !same_direction ? std::nullopt : std::optional{true});
      }
      const size_t draws = i || tied ? 12 : camera::internal::MAX_LIST_OPERATIONS + 1;
      for (size_t n = 0; n < draws; ++n) observe.DepthDraw(NATIVE, true);
      if (want_depth) {
        D3D12_RESOURCE_BARRIER transition{};
        transition.Transition = {reinterpret_cast<ID3D12Resource*>(DEPTH + i), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                 D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        observe.DepthBarriers(NATIVE, {&transition, 1});
      }
    }
    if (unsubmitted) {
      observe.AddList(LIST + 1, NATIVE + 1, SOURCE.device, ListKind::D12_DIRECT);
      observe.ResetList(LIST + 1);
      observe.HintDepth(NATIVE + 1, hint);
      observe.CloseList(LIST + 1);
    } else if (hint) {
      observe.HintDepth(NATIVE, hint);
    }
    if (overwrite) observe.NativeDepthOverwrite(NATIVE, overwrite);
    observe.CloseList(LIST);
    NativeBatch(&observe, SOURCE, true, NATIVE);
    motion = {};
    observe.SealFrame(token, target, want_motion ? &motion : nullptr, nullptr, &fields);
  };
  frame(true, true);
  const auto first = fields.primary_depth;
  const auto second = fields.depth;
  const auto first_motion = motion;
  const auto second_motion = fields.motion;
  Check(first.surface.depth_resource == DEPTH && first.direction_known && first.reversed
            && second.surface.depth_resource == DEPTH + 1 && !second.direction_known,
        "independent D candidates retain their own known or unknown direction");
  Check(first_motion.owner.get() == hold(MOTION).get() && second_motion.owner.get() == hold(MOTION + 1).get()
            && first_motion.key != second_motion.key && first.generation != second.generation,
        "both submitted velocity and depth candidates have distinct allocation keys");
  Check(observe.CurrentBorrow(first) && observe.CurrentBorrow(second), "both live D reads share the same queue turn");
  const auto interim = observe.Activate(SOURCE, false);
  Check(observe.WatchVelocity(interim, SOURCE, buffers, true, true), "observe the gap before the Direct reader");
  observe.ResetList(LIST);
  observe.NativeDepthOverwrite(NATIVE, second.surface.depth_resource);
  observe.CloseList(LIST);
  NativeBatch(&observe, SOURCE, true, NATIVE);
  D3D12_RESOURCE_STATES current{};
  Check(observe.CurrentBorrow(first) && !observe.CurrentBorrow(second)
            && observe.CurrentVelocity(second_motion.token, current), "late write retires only the second depth");
  observe.SealFrame(interim, target);
  observe.Feedback(SOURCE, 16, {.accepted_motion = second_motion.key, .accepted_depth = second.generation});
  frame(true, true);
  Check(motion.key == first_motion.key && fields.primary_depth.generation == first.generation
            && !observe.CurrentBorrow(first), "feedback cannot cross a source epoch and old D does not stay leased");
  observe.Feedback(SOURCE, 17, {.accepted_motion = second_motion.key, .accepted_depth = second.generation});
  frame(true, true);
  Check(motion.key == second_motion.key && fields.primary_depth.generation == second.generation
            && !fields.motion.owner && !fields.depth.token, "pictures choose both winners and pause the alternatives");
  frame(true, true, DEPTH + 1);
  Check(motion.key == second_motion.key && fields.primary_depth.generation == first.generation,
        "post-draw overwrite removes only that depth, even if preferred");
  frame(false, true);
  Check(!motion.owner && fields.primary_depth.generation == second.generation, "two DSVs work without motion");
  frame(true, false);
  Check(!fields.primary_depth.token && motion.key == second_motion.key, "motion does not require any depth");
  observe.Feedback(SOURCE, 17, {.key = second_motion.key});
  frame(true, false);
  Check(motion.key == first_motion.key && !fields.motion.owner, "rejected allocation does not return as its own backup");
  observe.RemoveResource(SOURCE.device, MOTION + 1);
  frame(true, false);
  Check(fields.motion.key && fields.motion.key != second_motion.key, "a recycled address has no old rejection");
  SceneRule::Start("depth.attachment");
  ++target.frame.epoch;
  frame(true, true);
  const auto alternate = fields.depth.generation;
  observe.Feedback(SOURCE, target.frame.epoch, {.accepted_depth = alternate});
  Check(alternate && SceneRule::reports == 1, "real depth feedback identifies a distinct attachment role");
  ++target.frame.epoch;
  frame(true, true);
  Check(fields.primary_depth.generation == alternate && !fields.depth.token && fields.motion.owner,
        "confirmed target skips only depth alternatives, leaving motion discovery active");
  frame(true, true, DEPTH + 1);
  Check(fields.primary_depth.surface.depth_resource == DEPTH && !SceneRule::contradictions,
        "an overwritten depth cannot be selected by a saved rule");
  same_direction = true;
  frame(true, true);
  Check(fields.depth.token && fields.motion.owner, "ambiguous depth roles retain alternatives");
  db::exchange = nullptr;
  ++target.frame.epoch;
  tied = true;
  frame(false, true);
  const auto natural = fields.primary_depth.surface.depth_resource;
  hint = fields.depth.surface.depth_resource;
  Check(natural && hint && hint != natural, "the tie needs two real submitted DSVs");
  ++target.frame.epoch;
  unsubmitted = true;
  frame(false, true);
  Check(fields.primary_depth.surface.depth_resource == natural, "an unsubmitted shader read changed depth selection");
  ++target.frame.epoch;
  unsubmitted = false;
  frame(false, true);
  Check(fields.primary_depth.surface.depth_resource == hint && fields.depth.surface.depth_resource == natural,
        "a submitted SRV must break a cold depth tie without suppressing the alternate");
  hint = natural;
  frame(false, true);
  Check(fields.primary_depth.surface.depth_resource != hint, "a learned SRV displaced the established depth");
  ++target.frame.epoch;
  hint = DEPTH + 1;
  tied = false;
  frame(false, true);
  Check(fields.primary_depth.surface.depth_resource == DEPTH, "a weak SRV displaced a stronger writer");
  ++target.frame.epoch;
  tied = true;
  frame(false, true, hint);
  Check(fields.primary_depth.surface.depth_resource == DEPTH && !fields.depth.token,
        "an overwritten SRV nominated stale depth");
}

void TestD12SubmittedVelocity() {
  D3D12_RESOURCE_DESC image{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Width = 1024, .Height = 576, .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_R16G16_TYPELESS,
      .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
  Check(camera::VelocityView(image, DXGI_FORMAT_R16G16_FLOAT)
            && camera::VelocityView(image, DXGI_FORMAT_R16G16_UNORM)
            && camera::VelocityView(image, DXGI_FORMAT_R16G16_SNORM)
            && !camera::VelocityView(image, DXGI_FORMAT_R32G32_FLOAT), "velocity needs the actual typed RG view");
  Check(camera::VelocityView(image, DXGI_FORMAT_R16G16_UNORM, true)
            && camera::VelocityView(image, DXGI_FORMAT_R16G16_SNORM, true)
            && !camera::VelocityView(image, DXGI_FORMAT_R32G32_FLOAT, true), "local SRV uses typed velocity family");
  image.Format = DXGI_FORMAT_R32G32_FLOAT;
  Check(camera::VelocityView(image, image.Format), "whole RG32F render target");
  Check(!camera::VelocityView(image, DXGI_FORMAT_R16G16B16A16_SNORM), "equal byte width does not imply a copy family");
  image.Format = DXGI_FORMAT_R16G16B16A16_TYPELESS;
  Check(camera::VelocityView(image, DXGI_FORMAT_R16G16B16A16_SNORM)
            && camera::VelocityView(image, DXGI_FORMAT_R16G16B16A16_UNORM)
            && !camera::VelocityView(image, DXGI_FORMAT_R16G16B16A16_FLOAT), "typed velocity RTV on typeless RGBA16");
  image.Format = DXGI_FORMAT_R16G16B16A16_SNORM;
  Check(camera::VelocityView(image, image.Format), "whole signed RGBA16 render target");
  image.SampleDesc.Count = 4;
  Check(!camera::VelocityView(image, image.Format), "multisampled velocity cannot be copied directly");

  camera::Observer observe;
  constexpr uintptr_t OUTPUT = 2400, RG = 2500, WRITER = 1300, TRANSITION = 1301;
  const std::array<uintptr_t, 1> buffers{OUTPUT};
  const auto hold = [](uintptr_t id) { return std::shared_ptr<void>(reinterpret_cast<void*>(id), [](void*) {}); };
  camera::VelocityTarget velocity{hold(RG), DXGI_FORMAT_R16G16_FLOAT, 1024, 576};
  const camera::VelocityTarget buffer{hold(OUTPUT), DXGI_FORMAT_R16G16_FLOAT, 1280, 720};
  constexpr camera::Viewport render{.width = 960.f, .height = 540.f};
  camera::FrameTarget frame{.source = SOURCE, .frame = {.epoch = 7}, .viewport = {.width = 1280.f, .height = 720.f}};
  enum class Fault { NONE, NO_DRAW, NOT_SUBMITTED, OUTPUT, PREDICATED, OFFSET, CLEAR, SPLIT, FOREIGN, REPLAY,
                     LOCAL_DRAWS, UNRELATED, OTHER_ALIAS, ALIAS };
  const auto capture = [&](Fault fault) {
    const auto token = observe.Activate(SOURCE, false);
    ++frame.frame.sequence;
    Check(observe.WatchVelocity(token, SOURCE, buffers), "independent velocity request");
    if (frame.frame.sequence == 1) {
      observe.AddList(LIST, WRITER, SOURCE.device, ListKind::D12_DIRECT);
      observe.AddList(LIST + 1, TRANSITION, SOURCE.device, ListKind::D12_DIRECT);
      observe.AddList(LIST + 2, WRITER + 2, SOURCE.device, ListKind::D12_DIRECT);
      observe.ResetList(LIST + 2);
      observe.NativeDepthOverwrite(WRITER + 2, RG + 1);
      observe.CloseList(LIST + 2);
    }
    if (fault != Fault::REPLAY) {
      // The tail was recorded and closed before the writer, then submitted after it.
      observe.ResetList(LIST + 1);
      D3D12_RESOURCE_BARRIER barrier{};
      barrier.Transition = {static_cast<ID3D12Resource*>(velocity.owner.get()), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
      if (fault == Fault::SPLIT) barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
      observe.DepthBarriers(TRANSITION, {&barrier, 1});
      if (fault == Fault::CLEAR) observe.NativeDepthOverwrite(TRANSITION, RG);
      if (fault == Fault::ALIAS || fault == Fault::OTHER_ALIAS) {
        D3D12_RESOURCE_BARRIER alias{.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING};
        alias.Aliasing = {fault == Fault::ALIAS ? reinterpret_cast<ID3D12Resource*>(RG) : nullptr,
                          reinterpret_cast<ID3D12Resource*>(RG + 1)};
        observe.DepthBarriers(TRANSITION, {&alias, 1});
      }
      observe.CloseList(LIST + 1);
      observe.ResetList(LIST);
      auto area = render;
      if (fault == Fault::OFFSET) area.x = 8.f;
      observe.BindViewport(LIST, area);
      const auto& target = fault == Fault::OUTPUT ? buffer : velocity;
      observe.BindVelocity(LIST, {&target, 1});
      if (fault != Fault::NO_DRAW) observe.DepthDraw(WRITER, fault != Fault::PREDICATED);
      if (fault == Fault::LOCAL_DRAWS) {
        observe.BindViewport(LIST, {.width = 320.f, .height = 200.f});
        observe.DepthDraw(WRITER, true);
        observe.BindViewport(LIST, {.x = 320.f, .y = 12.f, .width = 320.f, .height = 200.f});
        observe.DepthDraw(WRITER, true);
      }
      observe.BindVelocity(LIST, {});
      observe.CloseList(LIST);
    }
    if (fault != Fault::NOT_SUBMITTED) NativeBatch(&observe, SOURCE, true, WRITER);
    NativeBatch(&observe, fault == Fault::FOREIGN ? OTHER_QUEUE : SOURCE, true, TRANSITION);
    if (fault == Fault::UNRELATED) {
      NativeBatch(&observe, SOURCE, true, WRITER + 2, WRITER + 10);
      NativeBatch(&observe, OTHER_QUEUE, true, WRITER + 11);
      observe.AddList(LIST + 3, WRITER + 3, SOURCE.device, ListKind::D12_DIRECT);
      observe.ResetList(LIST + 3);
      for (size_t i = 0; i <= camera::internal::MAX_LIST_OPERATIONS; ++i) {
        observe.NativeDepthOverwrite(WRITER + 3, RG + 2 + i % 2);
      }
      observe.CloseList(LIST + 3);
      NativeBatch(&observe, SOURCE, true, WRITER + 3);
      observe.InvalidateNativeSubmission(OTHER_QUEUE);
    }
    camera::VelocityTarget candidate;
    Check(!observe.SealFrame(token, frame, &candidate), "a velocity draw cannot create a DSV receipt");
    return candidate;
  };
  const auto picked = capture(Fault::NONE);
  Check(picked.owner == velocity.owner && picked.width == 960 && picked.height == 540
            && picked.format == velocity.format && picked.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        "current RG-only draw carries submitted final state and the actual render area");
  Check(!capture(Fault::REPLAY).owner, "old recording does not renew a velocity candidate");
  for (const auto fault : {Fault::NO_DRAW, Fault::NOT_SUBMITTED, Fault::OUTPUT, Fault::PREDICATED,
                           Fault::OFFSET, Fault::CLEAR, Fault::SPLIT, Fault::ALIAS, Fault::FOREIGN}) {
    Check(!capture(fault).owner, "velocity requires a local forwarded draw, eligible view and known tail");
  }
  Check(capture(Fault::NONE).owner == velocity.owner, "new current recording recovers without D");
  const auto references = velocity.owner.use_count();
  for (const auto fault : {Fault::LOCAL_DRAWS, Fault::UNRELATED, Fault::OTHER_ALIAS}) {
    const auto current = capture(fault);
    Check(current.owner == velocity.owner && current.width == 960 && current.height == 540
              && current.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE && current.key == picked.key,
          "unrelated lists and local viewports retain the current velocity grid and final state");
  }
  Check(velocity.owner.use_count() == references, "velocity identity does not pin the application image");
  velocity.owner = hold(RG + 4);
  const auto alternate = capture(Fault::NONE);
  velocity.owner = picked.owner;
  Check(alternate.key && alternate.key != picked.key && capture(Fault::NONE).key == picked.key,
        "alternating velocity allocations retain distinct keys");
  velocity.owner = alternate.owner;
  Check(capture(Fault::NONE).key == alternate.key, "the second velocity allocation survives rotation");
  observe.RemoveResource(SOURCE.device, RG);
  velocity.owner = picked.owner;
  velocity.format = DXGI_FORMAT_R16G16B16A16_SNORM;
  const auto reused = capture(Fault::NONE);
  Check(reused.owner == velocity.owner && reused.format == velocity.format,
        "submitted signed velocity retains its view");
  Check(picked.key && reused.key && reused.key != picked.key, "recycled address gets a new velocity identity");
  D3D12_RESOURCE_STATES live{};
  Check(!observe.VelocityArmed() && observe.CurrentVelocity(reused.token, live) && live == reused.state,
        "sealing retires collection but keeps the single submitted image available");
  const auto next = observe.Activate(SOURCE, false);
  Check(observe.WatchVelocity(next, SOURCE, std::array<uintptr_t, 1>{OUTPUT}, true)
            && observe.DirectVelocity(), "local motion does not depend on DSV arming");
  observe.AddList(LIST + 4, WRITER + 4, SOURCE.device, ListKind::D12_COMPUTE);
  observe.ResetList(LIST + 4);
  D3D12_TEXTURE_BARRIER read{.SyncBefore = D3D12_BARRIER_SYNC_COMPUTE_SHADING,
      .SyncAfter = D3D12_BARRIER_SYNC_COMPUTE_SHADING, .AccessBefore = D3D12_BARRIER_ACCESS_SHADER_RESOURCE,
      .AccessAfter = D3D12_BARRIER_ACCESS_SHADER_RESOURCE, .LayoutBefore = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE,
      .LayoutAfter = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, .pResource = reinterpret_cast<ID3D12Resource*>(RG)};
  D3D12_BARRIER_GROUP group{.Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = 1};
  group.pTextureBarriers = &read;
  observe.DepthLayouts(WRITER + 4, {&group, 1});
  observe.CloseList(LIST + 4);
  NativeBatch(&observe, OTHER_QUEUE, false, WRITER + 4);
  Check(observe.CurrentVelocity(reused.token, live), "parallel SRV read leaves the selected motion usable");
  observe.ResetList(LIST);
  observe.NativeDepthOverwrite(WRITER, RG + 1);
  observe.CloseList(LIST);
  NativeBatch(&observe, SOURCE, true, WRITER);
  Check(observe.CurrentVelocity(reused.token, live), "an unrelated late writer did not touch the borrowed target");
  observe.ResetList(LIST);
  observe.NativeDepthOverwrite(WRITER, RG);
  observe.CloseList(LIST);
  NativeBatch(&observe, SOURCE, true, WRITER);
  Check(!observe.CurrentVelocity(reused.token, live), "late overwrite retired only the selected attachment");

  observe.ResetList(LIST);
  observe.BindViewport(LIST, render);
  observe.BindVelocity(LIST, {&velocity, 1});
  observe.DepthDraw(WRITER, true);
  read.SyncBefore = D3D12_BARRIER_SYNC_RENDER_TARGET;
  read.AccessBefore = D3D12_BARRIER_ACCESS_RENDER_TARGET;
  read.LayoutBefore = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
  observe.DepthLayouts(WRITER, {&group, 1});
  observe.CloseList(LIST);
  NativeBatch(&observe, SOURCE, true, WRITER);
  const auto color_viewport = frame.viewport;
  frame.viewport = {.width = 640.f, .height = 360.f};
  ++frame.frame.sequence;
  camera::VelocityTarget full;
  observe.SealFrame(next, frame, &full, &color_viewport);
  Check(full.owner == velocity.owner && full.width == 960 && full.height == 540
            && full.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        "a smaller depth viewport does not clip a readable motion grid");
}

void TestD12SubmittedDepth() {
  enum class Fault { NONE, UNKNOWN_DIRECTION, DIRECTION_CONFLICT, LATE_CLEAR, REVERSE_ORDER, WRONG_QUEUE,
                     FOREIGN, OTHER_WRITE, DISCARD, ALIAS, SPLIT, PIXEL_ONLY, OTHER_BUFFER, REPLACED,
                     COMPUTE_READ, COMPUTE_ALIAS, ENHANCED, ENHANCED_DISCARD, ENHANCED_SPLIT, COMPUTE_LAYOUT,
                     ADJACENT, OVERLAP, UNKNOWN_PLACEMENT };
  const auto capture = [](Fault fault) {
    camera::Observer observe;
    auto token = observe.Activate(SOURCE, false);
    constexpr uintptr_t output = 2000;
    constexpr camera::Viewport full{.width = 1280.f, .height = 720.f};
    const auto owner = std::shared_ptr<void>(reinterpret_cast<void*>(MAIN_DEPTH), [](void*) {});
    const auto draw = [&] {
      observe.BindViewport(LIST, full);
      observe.BindDepth(LIST, MAIN_DSV, MAIN_DEPTH, owner);
      observe.DrawGeometry(LIST);
    };
    for (uint64_t i = 0; i < 3; ++i) observe.AddList(LIST + i, 1000 + i, SOURCE.device, ListKind::D12_DIRECT);
    draw();
    observe.CloseList(LIST);
    NativeBatch(&observe, SOURCE, true, 1000);
    camera::FrameTarget target{.source = SOURCE, .frame = {.epoch = 1, .sequence = 1}, .viewport = full};
    const auto previous = observe.SealFrame(token, target);
    token = observe.Activate(SOURCE, false);
    const std::array<uintptr_t, 1> buffers{output};
    if (!previous || !observe.ArmDepth(token, *previous, 12, buffers, {}, nullptr, true)) return false;
    for (uint64_t i = 0; i < 3; ++i) observe.ResetList(LIST + i);
    const auto read = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                    | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {reinterpret_cast<ID3D12Resource*>(MAIN_DEPTH), 0, D3D12_RESOURCE_STATE_DEPTH_WRITE, read};
    if (fault == Fault::PIXEL_ONLY) barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (fault == Fault::SPLIT) barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
    if (fault == Fault::COMPUTE_READ) barrier.Transition.StateAfter |= D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (fault == Fault::ENHANCED || fault == Fault::ENHANCED_DISCARD || fault == Fault::ENHANCED_SPLIT
        || fault == Fault::COMPUTE_LAYOUT) {
      D3D12_TEXTURE_BARRIER texture{.SyncBefore = D3D12_BARRIER_SYNC_DEPTH_STENCIL,
          .SyncAfter = D3D12_BARRIER_SYNC_COMPUTE_SHADING, .AccessBefore = D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE,
          .AccessAfter = D3D12_BARRIER_ACCESS_SHADER_RESOURCE, .LayoutBefore = D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE,
          .LayoutAfter = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, .pResource = barrier.Transition.pResource};
      if (fault == Fault::ENHANCED_DISCARD) texture.Flags = D3D12_TEXTURE_BARRIER_FLAG_DISCARD;
      if (fault == Fault::ENHANCED_SPLIT) texture.SyncAfter = D3D12_BARRIER_SYNC_SPLIT;
      if (fault == Fault::COMPUTE_LAYOUT) texture.LayoutAfter = D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE;
      D3D12_BARRIER_GROUP group{.Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = 1};
      group.pTextureBarriers = &texture;
      observe.DepthLayouts(1001, {&group, 1});
      texture.Subresources.IndexOrFirstMipLevel = 1;
      texture.Flags = D3D12_TEXTURE_BARRIER_FLAG_DISCARD;
      observe.DepthLayouts(1001, {&group, 1});  // Stencil only.
    } else {
      observe.DepthBarriers(1001, {&barrier, 1});
    }
    observe.CloseList(LIST + 1);
    // The first pass only writes depth. The late indirect draw neither
    // supplies orientation nor changes the last declared resource state.
    if (fault != Fault::UNKNOWN_DIRECTION) observe.DepthPipeline(LIST, {}, true);
    draw();
    for (uint32_t i = 0; i < ::scene_feed::live_policy::kMinSceneDraws; ++i) observe.DepthDraw(1000, true);
    if (fault == Fault::DIRECTION_CONFLICT) {
      observe.DepthPipeline(LIST, {}, false);
      observe.DepthDraw(1000, true);
    }
    observe.CloseList(LIST);
    observe.BindDepth(LIST + 2, MAIN_DSV, MAIN_DEPTH, owner);
    observe.IndirectCommands(LIST + 2);
    observe.InvalidateDepthRecording(1002, true);
    if (fault == Fault::LATE_CLEAR) {
      observe.DepthClearView(LIST + 2, MAIN_DEPTH, MAIN_DSV);
      observe.DepthClear(1002, MAIN_DSV, true);
    }
    if (fault == Fault::DISCARD) observe.NativeDepthOverwrite(1002, MAIN_DEPTH);
    if (fault == Fault::ALIAS) {
      barrier = {};
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
      observe.DepthBarriers(1002, {&barrier, 1});
    }
    observe.CloseList(LIST + 2);
    if (fault == Fault::REVERSE_ORDER) NativeBatch(&observe, SOURCE, true, 1001);
    NativeBatch(&observe, SOURCE, true, 1000);
    if (fault == Fault::WRONG_QUEUE) ForeignBatch(&observe, OTHER_QUEUE, 1001);
    else if (fault != Fault::REVERSE_ORDER) NativeBatch(&observe, SOURCE, true, 1001);
    NativeBatch(&observe, SOURCE, true, 1002);
    if (fault == Fault::FOREIGN) ForeignBatch(&observe, OTHER_QUEUE, 1000);
    observe.AddList(LIST + 3, 1003, SOURCE.device, ListKind::D12_COMPUTE);
    observe.ResetList(LIST + 3);
    D3D12_RESOURCE_BARRIER alias{.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING};
    if (fault == Fault::COMPUTE_ALIAS) alias.Aliasing.pResourceBefore = reinterpret_cast<ID3D12Resource*>(MAIN_DEPTH);
    if (fault == Fault::ADJACENT) alias.Aliasing.pResourceAfter = reinterpret_cast<ID3D12Resource*>(ALT_DEPTH);
    if (fault == Fault::OVERLAP) alias.Aliasing.pResourceAfter = reinterpret_cast<ID3D12Resource*>(SHADOW_DEPTH);
    if (fault == Fault::UNKNOWN_PLACEMENT) alias.Aliasing.pResourceAfter = reinterpret_cast<ID3D12Resource*>(output);
    observe.DepthBarriers(1003, {&alias, 1}, [](ID3D12Resource* image) -> ::scene_feed::order::Placement {
      static const int heap = 0;
      const auto id = reinterpret_cast<uintptr_t>(image);
      if (id == MAIN_DEPTH) return {&heap, 32, 16};
      if (id == ALT_DEPTH) return {&heap, 48, 16};
      if (id == SHADOW_DEPTH) return {&heap, 40, 16};
      return {};
    });
    observe.NativeDepthOverwrite(1003, fault == Fault::OTHER_WRITE ? MAIN_DEPTH : ALT_DEPTH);
    observe.CloseList(LIST + 3);
    ForeignBatch(&observe, OTHER_QUEUE, 1003);
    target.frame.sequence = 2;
    const auto current = observe.SealFrame(token, target);
    if (!current) return false;
    const auto selected = observe.BorrowDepth(*current, fault == Fault::REPLACED ? 13 : 12,
                                             fault == Fault::OTHER_BUFFER ? output + 1 : output);
    if (!selected) return false;
    if (fault == Fault::UNKNOWN_DIRECTION) return !selected->direction_known && !selected->reversed && observe.CurrentBorrow(*selected);
    if (fault == Fault::COMPUTE_READ) return selected->state == (read | D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (fault == Fault::ENHANCED) return selected->state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (fault != Fault::NONE) return true;
    if (selected->state != read || !selected->reversed || !observe.CurrentBorrow(*selected)) return false;
    token = observe.Activate(SOURCE, false);
    if (!observe.ArmDepth(token, *current, 12, buffers, {}, nullptr, true)) return false;
    observe.ResetList(LIST);
    observe.NativeDepthOverwrite(1000, ALT_DEPTH);
    observe.CloseList(LIST);
    NativeBatch(&observe, SOURCE, true, 1000);
    if (!observe.CurrentBorrow(*selected)) return false;
    observe.ResetList(LIST);
    observe.NativeDepthOverwrite(1000, MAIN_DEPTH);
    observe.CloseList(LIST);
    NativeBatch(&observe, SOURCE, true, 1000);
    return !observe.CurrentBorrow(*selected);
  };
  Check(capture(Fault::NONE), "ordinary depth follows the submitted lists and expires on a subsequent resource write");
  Check(capture(Fault::COMPUTE_READ), "a nameless compute alias preserves the entire concurrent read mask");
  Check(capture(Fault::ADJACENT), "an incoming allocation in a separate heap range preserves scene depth");
  Check(!capture(Fault::OVERLAP) && !capture(Fault::UNKNOWN_PLACEMENT), "unresolved or overlapping alias retires the DSV");
  Check(capture(Fault::ENHANCED), "an enhanced SRV layout supports reading in place without touching stencil");
  Check(capture(Fault::UNKNOWN_DIRECTION), "unknown direction keeps a current, readable DSV without asserting forward Z");
  for (auto fault : {Fault::DIRECTION_CONFLICT, Fault::LATE_CLEAR, Fault::REVERSE_ORDER,
                     Fault::COMPUTE_ALIAS, Fault::ENHANCED_DISCARD, Fault::ENHANCED_SPLIT, Fault::COMPUTE_LAYOUT,
                     Fault::WRONG_QUEUE, Fault::FOREIGN, Fault::DISCARD, Fault::ALIAS, Fault::SPLIT,
                     Fault::OTHER_WRITE, Fault::PIXEL_ONLY, Fault::OTHER_BUFFER, Fault::REPLACED}) {
    Check(!capture(fault), "invalid direction, state, ownership or submission cannot authorize a borrowed DSV");
  }
}

void TestD12DepthObserver() {
  namespace api = reshade::api;
  api::depth_stencil_desc state;
  state.depth_enable = true;
  state.depth_write_mask = true;
  state.depth_func = api::compare_op::greater_equal;
  api::format depth_format = api::format::d32_float, rgba = api::format::r8g8b8a8_unorm;
  api::blend_desc blend;
  api::shader_desc shader{.code = &rgba, .code_size = sizeof(rgba)};
  const api::pipeline_subobject parts[] = {
      {api::pipeline_subobject_type::pixel_shader, 1, &shader},
      {api::pipeline_subobject_type::depth_stencil_state, 1, &state},
      {api::pipeline_subobject_type::depth_stencil_format, 1, &depth_format},
      {api::pipeline_subobject_type::render_target_formats, 1, &rgba},
      {api::pipeline_subobject_type::blend_state, 1, &blend}};
  Check(camera::internal::DepthWriteDirection(parts) == true, "D12 immutable PSO establishes reverse depth");
  {
    auto mrt = std::to_array(parts);
    api::format formats[]{rgba, api::format::r16g16_float};
    mrt[3] = {api::pipeline_subobject_type::render_target_formats, 2, formats};
    uint8_t slots = 0;
    Check(!camera::internal::DepthWriteDirection(mrt)
              && camera::internal::DepthWriteDirection(mrt, false, &slots) == true && slots == 3,
          "MRT can identify RGB slots without enabling the single-color private copy");
    std::swap(formats[0], formats[1]);
    blend.render_target_write_mask[0] = 0;
    Check(camera::internal::DepthWriteDirection(mrt, false, &slots) == true && slots == 2,
          "only writable RTV slots can identify the displayed buffer");
    Check(camera::internal::DepthWriteDirection(std::span{mrt}.subspan(1), false, &slots) == true && slots == 0,
          "MRT without a pixel shader provides direction only");
    blend = {};
  }
  for (const auto format : {api::format::d32_float_s8_uint, api::format::d24_unorm_s8_uint, api::format::d16_unorm}) {
    depth_format = format;
    Check(camera::internal::DepthWriteDirection(parts) == true, "typed DSV writers preserve the depth convention");
  }
  for (const auto format : {api::format::r32_float_x8_uint, api::format::r24_unorm_x8_uint, api::format::r16_unorm}) {
    depth_format = format;
    Check(!camera::internal::DepthWriteDirection(parts), "a depth shader view cannot identify a DSV writer");
  }
  depth_format = api::format::d32_float;
  Check(!camera::internal::DepthWriteDirection(std::span{parts}.subspan(1)), "D12 missing pixel shader excludes color provenance");
  Check(camera::internal::DepthWriteDirection(std::span{parts}.subspan(1), false) == true,
        "the depth-only prepass can establish a comparison direction without proving a color writer");
  state.depth_func = api::compare_op::less;
  Check(camera::internal::DepthWriteDirection(parts) == false, "D12 conventional depth compares in the opposite direction");
  state.depth_write_mask = false;
  Check(!camera::internal::DepthWriteDirection(parts), "D12 read-only PSO cannot establish a depth writer");
  state.depth_write_mask = true;
  blend.render_target_write_mask[0] = 0;
  Check(!camera::internal::DepthWriteDirection(parts), "D12 depth-only PSO cannot claim the displayed color");

  D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = 1280, .Height = 720,
                           .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_R32_TYPELESS,
                           .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
  auto color = desc;
  color.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  color.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  Check(camera::internal::WholeDepthTarget(desc, color), "D12 singleton typeless allocation can have a D32 view");
  desc.Format = DXGI_FORMAT_D32_FLOAT;
  Check(camera::internal::WholeDepthTarget(desc, color), "D12 singleton D32 allocation accepted");
  for (const auto format : {DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R32G8X24_TYPELESS,
                            DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24G8_TYPELESS,
                            DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_TYPELESS}) {
    desc.Format = format;
    Check(camera::internal::WholeDepthTarget(desc, color), "typed and typeless depth allocations accepted");
  }
  for (const auto format : {DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
                            DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_FLOAT}) {
    desc.Format = format;
    Check(!camera::internal::WholeDepthTarget(desc, color), "a shader view or color allocation cannot supply a DSV");
  }
  desc.Format = DXGI_FORMAT_D32_FLOAT;
  desc.SampleDesc.Count = 2;
  Check(!camera::internal::WholeDepthTarget(desc, color), "D12 MSAA depth excluded");
  desc.SampleDesc.Count = 1;
  desc.DepthOrArraySize = 2;
  Check(!camera::internal::WholeDepthTarget(desc, color), "D12 array depth excluded");

  enum class Fault { NONE, NORMAL, LOAD, OFFSCREEN, CLEAR_CANCELLED, CLEAR_REPLACED, PREDICATED, NO_DRAW, WRONG_DIRECTION, SCISSOR, MISMATCHED_SIZE,
                     SPLIT, COMMON, ALIAS, OVERWRITE, INDIRECT, DISCARDED, RERECORD, REPLAY, FOREIGN, OTHER_VIEW, RETIRED, RECYCLED,
                     NATIVE_COLOR, NATIVE_DEPTH, NATIVE_UNKNOWN_RTV, NATIVE_UNRELATED, NATIVE_BEFORE_DRAW, NATIVE_AFTER_CLOSE,
                     NATIVE_ALIAS_CLEAR, NATIVE_UNKNOWN_DSV, VIEW_ALIAS, VIEW_ALIAS_WRONG_MIP };
  enum class Hint { COMPLETE, INDIRECT, FOREIGN, RETIRED };
  const auto capture = [](Fault fault, Hint hint = Hint::COMPLETE) {
    constexpr uint64_t native = 1000, displayed = 2000;
    constexpr camera::Viewport full{.width = 1280.f, .height = 720.f};
    camera::Observer observe;
    auto token = observe.Activate(SOURCE, false);
    observe.AddList(LIST, native, SOURCE.device, ListKind::D12_DIRECT);
    auto owner = std::shared_ptr<void>(reinterpret_cast<void*>(MAIN_DEPTH), [](void*) {});
    const bool rebind = (fault == Fault::VIEW_ALIAS || fault == Fault::VIEW_ALIAS_WRONG_MIP);
    const auto original_subresource = (rebind ? std::optional{D12_DEPTH_SUBRESOURCE} : std::nullopt);
    auto bound_subresource = original_subresource;
    if (fault == Fault::VIEW_ALIAS_WRONG_MIP) {
      bound_subresource->mip = 1;
    }
    const auto bound_view = (rebind ? ALT_DSV : MAIN_DSV);
    const auto draw = [&](uint64_t view, const std::optional<camera::DepthSubresource>& subresource) {
      observe.BindViewport(LIST, full);
      observe.BindDepth(LIST, view, MAIN_DEPTH, owner, subresource);
      observe.DrawGeometry(LIST);
    };
    draw(MAIN_DSV, original_subresource);
    if (rebind) {
      draw(ALT_DSV, original_subresource);
    }
    if (hint == Hint::INDIRECT) {
      observe.IndirectCommands(LIST);
    }
    observe.CloseList(LIST);
    NativeBatch(&observe, SOURCE, true, native);
    if (hint == Hint::FOREIGN) {
      ForeignBatch(&observe, OTHER_QUEUE, 1001);
    }
    camera::FrameTarget target{.source = SOURCE, .frame = {.epoch = 1, .sequence = 1}, .viewport = full};
    const auto previous = observe.SealFrame(token, target);
    if (!previous) return false;
    if (hint == Hint::INDIRECT || hint == Hint::FOREIGN) {
      const auto diagnostics = observe.Diagnostics(SOURCE);
      Check(diagnostics.status == camera::CaptureStatus::INCOMPLETE && diagnostics.matching_views == 1
                && previous->surface.depth_resource == MAIN_DEPTH && previous->surface.depth_owner == owner,
            "a frame with unproven camera provenance can still select a live direct DSV");
    }
    if (hint == Hint::RETIRED) {
      observe.RemoveDepthView(SOURCE.device, MAIN_DSV);
    }
    token = observe.Activate(SOURCE, false);
    const std::array<uintptr_t, 2> buffers{displayed + 1, fault == Fault::OFFSCREEN ? displayed + 2 : displayed};
    // The CPU fixture exercises the live weak-owner check without creating a GPU reader.
    const std::shared_ptr<renodx::addons::dlss5::scene_feed::dx12::DepthRequest> request(owner, nullptr);
    if (observe.ArmDepth(token, *previous, 0, buffers) || observe.ArmDepth(token, *previous, 12, {})) return false;
    const bool armed = observe.ArmDepth(token, *previous, 12, buffers, request);
    if (hint == Hint::RETIRED) return !armed;
    if (!armed) return false;
    if (!observe.DepthArmed() || observe.CloseDepth(native)) return false;
    observe.ResetList(LIST);
    if (fault != Fault::LOAD) {
      observe.DepthClearView(LIST, MAIN_DEPTH, MAIN_DSV);
      if (fault != Fault::CLEAR_CANCELLED) observe.DepthClear(native, fault == Fault::CLEAR_REPLACED ? ALT_DSV : MAIN_DSV, fault != Fault::NORMAL);
    }
    observe.DepthPipeline(LIST, fault != Fault::WRONG_DIRECTION && fault != Fault::NORMAL);
    observe.DepthScissor(LIST, fault == Fault::SCISSOR ? 800 : 1280, 720);
    observe.DepthTargets(LIST, MAIN_DEPTH, bound_view, displayed, fault == Fault::MISMATCHED_SIZE ? 960 : 1280, 720,
                         0, {}, bound_subresource);
    if (fault == Fault::NATIVE_BEFORE_DRAW) observe.NativeDepthOverwrite(native, displayed);
    draw(bound_view, bound_subresource);
    constexpr std::array<double, 16> pose{.5625, 0, 0, .25, 0, 1, 0, 0, 0, 0, -.1, .9, 0, 0, 1, 0};
    if (fault == Fault::NONE) {
      observe.KnownCamera(native, MAIN_DEPTH, [&](uint32_t, uint32_t, auto use) { use(pose, true, 0.f, 0.f); });
    }
    if (fault != Fault::NO_DRAW) observe.DepthDraw(native, fault != Fault::PREDICATED);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {reinterpret_cast<ID3D12Resource*>(MAIN_DEPTH), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                          D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
    if (fault == Fault::SPLIT) barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
    if (fault == Fault::COMMON) barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    observe.DepthBarriers(native, {&barrier, 1});
    if (fault == Fault::ALIAS) {
      barrier = {};
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
      observe.DepthBarriers(native, {&barrier, 1});
    }
    if (fault == Fault::RECYCLED) observe.RemoveResource(SOURCE.device, displayed);
    if (fault == Fault::OVERWRITE) observe.DepthOverwrite(LIST, displayed);
    if (fault == Fault::NATIVE_COLOR) observe.NativeDepthOverwrite(native, displayed);
    if (fault == Fault::NATIVE_DEPTH) observe.NativeDepthOverwrite(native, MAIN_DEPTH);
    if (fault == Fault::NATIVE_UNKNOWN_RTV) observe.NativeDepthOverwrite(native, 0);
    if (fault == Fault::NATIVE_UNRELATED) {
      observe.NativeDepthOverwrite(native, displayed + 1);
      observe.NativeDepthOverwrite(native + 1, displayed);
      observe.DepthClearView(LIST, ALT_DEPTH, ALT_DSV);
      observe.DepthClear(native, ALT_DSV, false);
    }
    if (fault == Fault::NATIVE_ALIAS_CLEAR) observe.DepthClearView(LIST, MAIN_DEPTH, ALT_DSV);
    if (fault == Fault::NATIVE_ALIAS_CLEAR || fault == Fault::NATIVE_UNKNOWN_DSV) observe.DepthClear(native, ALT_DSV, true);
    if (fault == Fault::DISCARDED) observe.InvalidateDepthRecording(native);
    if (fault == Fault::INDIRECT) observe.IndirectCommands(LIST);
    if (fault == Fault::OTHER_VIEW) {
      observe.BindDepth(LIST, ALT_DSV, ALT_DEPTH);
      observe.DrawGeometry(LIST);
      target.depth_resource = MAIN_DEPTH;
    }
    const auto proof = observe.CloseDepth(native);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (fault == Fault::PREDICATED) {
      observe.CloseList(LIST);
      NativeBatch(&observe, SOURCE, true, native);
      target.frame.sequence = 2;
      observe.SealFrame(token, target);
      const auto armed = observe.Diagnostics(SOURCE).armed;
      Check(!proof && armed.frame == target.frame && armed.rtvs[1] == 1 && armed.paired_clears == 1
                && armed.draws == 1 && !armed.qualified && armed.closed == 1 && armed.invalid == 1
                && !armed.producer && !armed.submitted && armed.first_draw_reject
                && std::string_view(armed.first_draw_reject) == "predication",
            "a rejected depth recording is visible even without a producer");
    }
#endif
    if (!proof) return false;
    if (fault == Fault::RERECORD) {
      observe.ResetList(LIST);
      draw(bound_view, bound_subresource);
    }
    observe.CloseList(LIST);
    if (fault == Fault::NATIVE_AFTER_CLOSE) observe.NativeDepthOverwrite(native, displayed);
    if (hint != Hint::COMPLETE) {
      const std::array batch{reinterpret_cast<ID3D12CommandList*>(native)};
      if (!observe.CanReadDepth(SOURCE.queue, token, MAIN_DEPTH, batch)
          || observe.CanReadDepth(OTHER_QUEUE.queue, token, MAIN_DEPTH, batch)
          || observe.CanReadDepth(SOURCE.queue, token, ALT_DEPTH, batch)) return false;
    }
    NativeBatch(&observe, SOURCE, true, native);
    if (fault == Fault::REPLAY) NativeBatch(&observe, SOURCE, true, native);
    if (fault == Fault::FOREIGN) ForeignBatch(&observe, OTHER_QUEUE, native);
    target.frame.sequence = 2;
    const auto current = observe.SealFrame(token, target);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (fault == Fault::NONE || fault == Fault::REPLAY || fault == Fault::FOREIGN) {
      const auto armed = observe.Diagnostics(SOURCE).armed;
      Check(armed.frame == target.frame && armed.producer && armed.submitted && armed.direct == 1
                && !armed.copied && armed.transitioned == 1 && armed.qualified == 1 && !armed.invalid
                && armed.after_submit == (fault != Fault::NONE) && armed.foreign == (fault == Fault::FOREIGN)
                && armed.invalid_window == (fault != Fault::NONE),
            "a valid direct recording can still lose provenance after its first submission");
    }
#endif
    if (fault == Fault::RETIRED) observe.RemoveDepthView(SOURCE.device, MAIN_DSV);
    if (!current || observe.DepthArmed() || proof->reversed != (fault != Fault::NORMAL)
        || proof->state != barrier.Transition.StateAfter || proof->recording == 0 || proof->producer != native) return false;
    std::array<double, 16> projection{};
    camera::ProjectionInfo lens;
    return observe.ConfirmDepth(*proof, *current, 12, displayed, &projection, nullptr, &lens)
           && (fault != Fault::NONE || (projection == pose && lens.phase == camera::ProjectionPhase::DECLARED))
           && !observe.ConfirmDepth(*proof, *current, 13, displayed)
           && !observe.ConfirmDepth(*proof, *current, 12, displayed + 1);
  };
  Check(capture(Fault::NONE), "D12 depth needs a current draw, full transition, submission and displayed frame");
  Check(capture(Fault::LOAD), "a directional depth writer establishes reverse Z without another clear");
  Check(capture(Fault::NONE, Hint::INDIRECT), "a previous overlapping indirect event cannot veto a fresh D12 depth proof");
  Check(capture(Fault::NONE, Hint::FOREIGN), "a previous opaque foreign submission cannot veto a fresh D12 depth proof");
  Check(capture(Fault::NONE, Hint::RETIRED), "removing the previously selected DSV still revokes the D12 search hint");
  Check(!capture(Fault::INDIRECT, Hint::INDIRECT), "current indirect geometry still rejects a D12 depth capture");
  Check(!capture(Fault::FOREIGN, Hint::FOREIGN), "current foreign submission still rejects a D12 depth capture");
  Check(!capture(Fault::OTHER_VIEW, Hint::INDIRECT), "current competing depth view still rejects a D12 depth capture");
  Check(capture(Fault::NORMAL), "D12 normal depth survives without a guessed jitter");
  Check(capture(Fault::VIEW_ALIAS), "D12 current-generation color proof accepts a draw through a confirmed depth alias");
  Check(!capture(Fault::VIEW_ALIAS_WRONG_MIP), "D12 armed binding rejects another mip of the watched allocation");
  Check(capture(Fault::NATIVE_BEFORE_DRAW), "D12 prior color clear cannot revoke a later proven native draw");
  Check(capture(Fault::NATIVE_UNRELATED), "D12 unrelated native destinations and lists do not revoke the displayed draw");
  Check(!capture(Fault::OFFSCREEN), "D12 depth paired with offscreen color is rejected before a snapshot can be registered");
  Check(!capture(Fault::NATIVE_COLOR), "D12 raw copy, resolve or clear replacing the displayed color invalidates depth");
  Check(!capture(Fault::NATIVE_DEPTH), "D12 raw write to the DSV resource by any alias invalidates depth");
  Check(!capture(Fault::NATIVE_UNKNOWN_RTV), "D12 raw RTV clear without a current mapping cannot preserve color proof");
  Check(!capture(Fault::NATIVE_ALIAS_CLEAR), "D12 DSV clear using a second view of the source invalidates depth");
  Check(!capture(Fault::NATIVE_UNKNOWN_DSV), "D12 raw DSV clear without a matching host event may alias the source");
  Check(!capture(Fault::NATIVE_AFTER_CLOSE), "D12 submission rechecks the producing recording for late invalidation");
  for (auto fault : {Fault::CLEAR_CANCELLED, Fault::CLEAR_REPLACED, Fault::PREDICATED, Fault::NO_DRAW, Fault::WRONG_DIRECTION,
                     Fault::SCISSOR, Fault::MISMATCHED_SIZE, Fault::SPLIT, Fault::COMMON, Fault::ALIAS, Fault::OVERWRITE,
                     Fault::INDIRECT, Fault::DISCARDED, Fault::RERECORD, Fault::REPLAY, Fault::FOREIGN, Fault::OTHER_VIEW, Fault::RETIRED, Fault::RECYCLED}) {
    Check(!capture(fault), "D12 incomplete, ambiguous or invalidated depth fails closed");
  }
}

void TestD12UnwrittenRangeProvenance() {
  camera::Observer observe;
  auto token = observe.Activate(SOURCE);
  observe.AddList(LIST, 1000, SOURCE.device, ListKind::D12_DIRECT);
  observe.AddBuffer(SOURCE.device, VIEW_BUFFER, 256);
  observe.AddBuffer(SOURCE.device, PROJECTION_BUFFER, 128);
  const auto capture = [&observe](uint64_t interval, uint64_t sequence) {
    observe.BindLayout(LIST, ROOT_LAYOUT, 0, 0);
    observe.BindBuffer(LIST, 1, ROOT_LAYOUT, 2, 0, VIEW_BUFFER, 128, sizeof(camera::Matrix));
    observe.BindBuffer(LIST, 1, ROOT_LAYOUT, 6, 0, PROJECTION_BUFFER, 32, sizeof(camera::Matrix));
    BindMain(&observe, LIST);
    observe.DrawGeometry(LIST);
    observe.CloseList(LIST);
    NativeBatch(&observe, SOURCE, true, 1000);
    observe.SealFrame(interval, Target(sequence));
    return observe.Diagnostics(SOURCE).provenance;
  };
  const auto unwritten = capture(token, 1);
  Check(unwritten.bound_ranges == 2 && unwritten.never_legal_ranges == 2 && unwritten.unknown_ranges == 0
            && unwritten.cpu_byte_ranges == 0 && unwritten.scanned_windows == 0,
        "known bound D12 resource generations with no observed writer report never observed bytes");

  observe.Activate(OTHER_QUEUE);
  observe.AddList(80, 1001, SOURCE.device, ListKind::D12_OTHER);
  WriteMatrixBuffers(&observe, 0.15f, 80);
  observe.CloseList(80);
  NativeBatch(&observe, OTHER_QUEUE, false, 1001);
  token = observe.Activate(SOURCE);
  observe.ResetList(LIST);
  const auto different_writer = capture(token, 2);
  Check(different_writer.unknown_ranges == 2 && different_writer.never_legal_ranges == 0
            && different_writer.cpu_byte_ranges == 0 && different_writer.scanned_windows == 0,
        "present CPU bytes from another watched D12 queue remain outside the discovery input");
}
#include "standalone_camera_copy_dx12_tests.hpp"

}  // namespace

int main() {
#ifdef NR_NEXUS_DEV_CONTROL
  std::cout << "Standalone camera source fixture mode DEV\n";
#else
  std::cout << "Standalone camera source fixture mode ordinary\n";
#endif
  TestExplicitViewHandedness();
  TestD11Immediate();
  TestD11DepthOnlyObservation();
  TestD11MatrixObservationBoundaries();
  TestD11IndirectBeforeMatrixObservation();
  TestDrawSelectionAndPhase();
  TestAlternatingDepthAttachments();
  TestZeroCandidateProvenance();
  TestSelectedDepthProvenance();
  TestD11DepthViewAliases();
  TestD11DepthViewAliasBoundaries();
  TestDepthResourceLifetime();
  TestDeferredD11();
  TestDeferredD11MappedProvenance();
  TestSurfaceBudgetDiagnostics();
  TestManyDrawsWithChangingObjectBuffers();
  TestCandidateDiscoveryAndCooccurrence();
  TestLateProjectionInSameBindingRange();
  TestNewFieldWithSameCooccurrenceLayout();
  TestProjectionCenterRounding();
  TestCandidateSummaryBudget();
  TestUnprovenSecondaryDiagnostics();
  TestReplayedListBudgetDiagnostics();
  TestD12ExecutionAndNativeDepth();
#if defined(NR_NEXUS_DEV_CONTROL)
  TestD12DepthDiagnostics();
  TestD12DepthSubmitDiagnostics();
#endif
  TestD12DepthViewAliases();
  TestD12DepthObserver();
  TestD12BorrowWatch();
  TestD12SubmittedDepth();
  TestD12SubmittedVelocity();
  TestDirectedRoots();
  TestD12SceneAlternates();
  TestD12DepthColorCopy();
  TestD12FiniteBufferProvenance();
  TestD12UnwrittenRangeProvenance();
  std::cout << "Standalone camera source contracts: " << checks << " checks, " << failures << " failures\n";
  return failures == 0 ? 0 : 1;
}
