/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include "../../bridge/scene_audit_dx12.hpp"
#include "../../bridge/scene_reprojection.hpp"
#include "../d3d12_test_gpu.hpp"

#include <DirectXPackedVector.h>
#include <d3d12sdklayers.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

namespace {
namespace bridge = renodx::addons::dlss5::bridge;
namespace policy = ::scene_feed::live_policy;
using d3d12_test::Check;
using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;
constexpr UINT WIDTH = 640, HEIGHT = 360;

void Exercise(d3d12_test::Gpu& gpu, DXGI_FORMAT format, const char* evidence, bool unity = false, bool yz = false) {
  const bool half = format == DXGI_FORMAT_R16G16_FLOAT;
  const bool marker = format == DXGI_FORMAT_R16G16_UNORM;
  const bool snorm = format == DXGI_FORMAT_R16G16B16A16_SNORM;
  const bool rgba = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  const bool typed_view = snorm || rgba;
  auto color = gpu.Texture(WIDTH, HEIGHT);
  auto velocity = gpu.Texture(WIDTH, HEIGHT, typed_view ? DXGI_FORMAT_R16G16B16A16_TYPELESS : format);
  auto picture = gpu.CreateTextureTransfer(color.Get());
  auto vectors = gpu.CreateTextureTransfer(velocity.Get());
  const UINT width = half ? WIDTH / 2 : WIDTH, height = half ? HEIGHT / 2 : HEIGHT;
  const UINT stride = half || marker ? 4u : 8u;
  std::vector<uint32_t> pixels(WIDTH * HEIGHT);
  std::vector<uint8_t> raw(WIDTH * HEIGHT * stride, 0xcc);
  // The two strips move in different directions. The RG16 case uses a
  // padded, mirrored, half-resolution attachment in signed pixel units.
  for (UINT y = 0; y < height; ++y) {
    const float dx = y < height / 2 ? 4.f : -6.f;
    const float dy = y < height / 2 ? 2.f : 4.f;
    for (UINT x = 0; x < width; ++x) {
      if (marker) {
        const auto encode = [](float uv) { return static_cast<uint16_t>(std::lround(32767.f + uv * .499f * 65535.f)); };
        const std::array<uint16_t, 2> written{encode(-dx / WIDTH), encode(dy / HEIGHT)};
        // An explicit x marker, with unrelated nonzero y data.
        const auto pair = x < width / 8 ? std::array<uint16_t, 2>{0, 17} : written;
        std::memcpy(raw.data() + (y * WIDTH + x) * stride, pair.data(), stride);
      } else if (half) {
        const std::array pair{XMConvertFloatToHalf(unity ? -dx / WIDTH : -dx / 2),
                              XMConvertFloatToHalf(unity ? dy / HEIGHT : dy / 2)};
        std::memcpy(raw.data() + ((height - 1 - y) * WIDTH + x) * stride, pair.data(), stride);
      } else if (rgba) {
        const std::array packed{XMConvertFloatToHalf(dx / WIDTH), XMConvertFloatToHalf(-dy / HEIGHT),
                                XMConvertFloatToHalf(12.f), XMConvertFloatToHalf(-8.f)};
        std::memcpy(raw.data() + (y * WIDTH + x) * stride, packed.data(), stride);
      } else if (snorm) {
        // Leave a fixed, unrelated signal outside the selected signed pair.
        std::array<int16_t, 4> packed{-32768, 0, -32768, 32767};
        packed[yz ? 1 : 0] = static_cast<int16_t>(std::lround(dx * 32767.f / WIDTH));
        packed[yz ? 2 : 1] = static_cast<int16_t>(std::lround(-dy * 32767.f / HEIGHT));
        std::memcpy(raw.data() + (y * WIDTH + x) * stride, packed.data(), stride);
      } else {
        const std::array pair{dx / WIDTH, -dy / HEIGHT};
        std::memcpy(raw.data() + (y * WIDTH + x) * stride, pair.data(), stride);
      }
    }
  }
  const auto upload = [&](auto* image, auto& copy, const auto& bytes, UINT pitch) {
    gpu.Transition(image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(image, copy, reinterpret_cast<const uint8_t*>(bytes.data()), size_t{pitch} * HEIGHT, pitch);
    gpu.Transition(image, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  };
  upload(velocity.Get(), vectors, raw, WIDTH * stride);

  bridge::MotionAudit12 audit;
  const bridge::MotionAlternates12 channels{.encoding = renodx::addons::dlss5::scene_feed::ParseMotionEncoding("srv.yz", true)};
  renodx::addons::dlss5::temporal_backend::SparseMotionDx12 sparse;
  const auto record = [&](uint64_t key, uint64_t sequence, uint64_t reference, uint64_t completed,
                          const bridge::MotionAlternates12* alternatives = nullptr) {
    // Exercise the in-process typeless MRT and a shared compute read without
    // changing the known motion or the existing Carrier control.
    constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
    const auto color_state = typed_view ? D3D12_RESOURCE_STATE_COPY_DEST : common;
    const auto motion_state = typed_view ? D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE : common;
    if (typed_view) {
      gpu.Transition(color.Get(), common, color_state);
      gpu.Transition(velocity.Get(), common, motion_state);
    }
    auto* result = audit.Record(gpu.device.Get(), gpu.list.Get(), color.Get(), key ? velocity.Get() : nullptr, key, sequence, reference,
                                static_cast<UINT>(sequence % bridge::SLOT_COUNT), completed, gpu.serial + 1, width, height,
                                color_state, motion_state, typed_view ? format : DXGI_FORMAT_UNKNOWN,
                                half && sequence >= 2 ? ::scene_feed::engine_motion::Family::eUnityBuiltIn
                                                      : ::scene_feed::engine_motion::Family::eNone, &sparse,
                                (yz ? &channels : alternatives));
    Check((sparse.packed != nullptr) == (marker && result), "only a decoded marker field can be filled");
    if (sparse.packed) {
      Check(sparse.packed == velocity.Get() && sparse.format == format && sparse.width == width && sparse.height == height
          && sparse.scale_x < 0.f && sparse.scale_y > 0.f && !sparse.curve && !sparse.flipped, "preserve the winning decode");
    }
    if (typed_view) {
      gpu.Transition(velocity.Get(), motion_state, common);
      gpu.Transition(color.Get(), color_state, common);
    }
    return result;
  };
  const auto draw = [&](UINT frame, bool invert = false) {
    // Same translating noise as the production DX11 audit regression.
    for (UINT y = 0; y < HEIGHT; ++y) {
      for (UINT x = 0; x < WIDTH; ++x) {
        const UINT a = (x + frame * (y < HEIGHT / 2 ? 4 : -6)) >> 1;
        const UINT b = (y + frame * (y < HEIGHT / 2 ? 2 : 4)) >> 1;
        UINT noise = a * 0x219C8975u ^ b * 0xF32119DBu;
        noise ^= noise >> 13;
        noise *= 0x85EBCA6Bu;
        pixels[y * WIDTH + x] = (((noise >> 31) != 0) != invert ? 0xffffffffu : 0xff000000u);
      }
    }
    upload(color.Get(), picture, pixels, WIDTH * 4);
  };
  const auto verify = [&](ID3D12Resource* output) {
    auto read = gpu.CreateTextureTransfer(output);
    gpu.Transition(output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(output, read);
    gpu.Transition(output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    const auto bytes = gpu.ReadTexture(read);
    for (UINT y = 0; y < height; ++y) {
      const float dx = y < height / 2 ? 4.f : -6.f;
      const float dy = y < height / 2 ? 2.f : 4.f;
      for (UINT x = 0; x < width; ++x) {
        std::array<uint16_t, 2> uv{};
        std::memcpy(uv.data(), bytes.data() + (y * WIDTH + x) * 4, 4);
        if (marker && x < width / 8) {
          Check(uv[0] == 0 && uv[1] == 0, "marker leaked into ordinary UV delivery");
          continue;
        }
        const auto tolerance = marker ? .015f : .01f;
        Check(std::abs(XMConvertHalfToFloat(uv[0]) * WIDTH - dx) < tolerance
                  && std::abs(XMConvertHalfToFloat(uv[1]) * HEIGHT - dy) < tolerance, "wrong motion units, sign or row");
      }
    }
  };
  const auto start = gpu.serial;
  // A late Unity hint agrees with the mirrored UV case, but must lose to
  // the measured pixel reading on the other RG16F attachment.
  const UINT expected_pairs = (unity ? policy::kHintPairs : policy::kMinAuditPairs);
  const UINT LAST = expected_pairs + 1;
  for (UINT frame = 0; frame <= LAST; ++frame) {
    draw(frame);
    // Hide the first completion for one extra iteration. Collect must wait
    // for the supplied copy point, then ingest both receipts in order.
    const auto done = frame == 2 ? start : gpu.fence->GetCompletedValue();
    auto* output = record(17, frame + 1, frame, done);
    if (frame == 2) Check(!audit.Pairs(), "read an outstanding slot");
    if (frame == 3) Check(audit.Pairs() == 2, "failed to collect two completed pairs");
    if (frame < LAST) {
      Check(!output, "unproven raw vectors reached the consumer");
      gpu.Submit();
      continue;
    }
    Check(output && audit.State() == policy::AuditState::eProven && audit.Pairs() == expected_pairs
              && audit.BestRatio() < .1, "upstream reprojection proof");
    Check(output->GetDesc().Format == DXGI_FORMAT_R16G16_FLOAT && output->GetDesc().Width == WIDTH,
          "decoded Carrier plane");
    verify(output);
    std::printf("%s BridgeMotion raw=%s active=%ux%u pairs=%u ratio=%.6f pixels=%u\n", evidence,
                marker ? "RG16_UNORM" : half ? "RG16F" : yz ? "RGBA16_SNORM_YZ" : snorm ? "RGBA16_SNORM" : rgba ? "RGBA16F" : "RG32F",
                width, height, audit.Pairs(), audit.BestRatio(), width * height);
  }
  Check(!record(17, LAST + 3, LAST + 2, gpu.serial), "skipped source used an unrelated reference");
  gpu.Submit();
  UINT sequence = LAST + 3;
  if (half) {
    if (unity) return;
    // The mirrored pixel reading has a nonzero index. Invert the translated
    // picture as in the DX11 test so the winning reading loses both windows.
    constexpr UINT LOSS = policy::kWatchWindowPairs * policy::kLostWindows;
    for (UINT pair = 1; pair <= LOSS; ++pair) {
      sequence = policy::kWatchEveryFrames * pair;
      draw(0);
      Check(!record(17, sequence, sequence - 1, gpu.serial), "watch crossed a reference gap");
      gpu.Submit();
      ++sequence;
      draw(1, true);
      Check(record(17, sequence, sequence - 1, gpu.serial)
                && audit.PendingCosts(sequence % bridge::SLOT_COUNT) == policy::kMaxHypotheses,
            "a hinted watch needs every reading to distinguish neutral pictures");
      gpu.Submit();
    }

    // Hold the last loss in flight across the next watch. Its two frames use
    // the two other slots. Their full comparison starts the new learning run.
    const auto completed = gpu.serial - 1;
    sequence += policy::kWatchEveryFrames - 1;
    draw(0);
    Check(!record(17, sequence, sequence - 1, completed), "watch reference gap with delayed completion");
    gpu.Submit();
    ++sequence;
    draw(1);
    Check(record(17, sequence, sequence - 1, completed)
              && audit.PendingCosts(sequence % bridge::SLOT_COUNT) == policy::kMaxHypotheses,
          "in-flight loss requires all readings for possible relearning");
    gpu.Submit();
    ++sequence;
    Check(!record(17, sequence, sequence - 1, gpu.serial) && audit.State() == policy::AuditState::eLearning
              && audit.Pairs() == 1 && audit.BestRatio() < .1, "watch loss and ordered full-cost relearning");
    gpu.Submit();
  }
  ++sequence;
  Check(!record(18, sequence, sequence - 1, gpu.serial) && !audit.Pairs(), "changed attachment inherited proof");
  gpu.Submit();
  audit.Discontinuity();
  ++sequence;
  draw(0);
  Check(!record(18, sequence, sequence - 1, gpu.serial) && !audit.Pairs(), "resumed with stale luminance history");
  gpu.Submit();
  if (format == DXGI_FORMAT_R32G32_FLOAT) {
    // A new allocation must win again. The source still has the same
    // layout and no engine suggestion, so four strong pairs now suffice.
    for (UINT frame = 1; frame <= policy::kHintPairs + 1; ++frame) {
      ++sequence;
      draw(frame);
      auto* decoded = record(18, sequence, sequence - 1, gpu.serial);
      if (frame <= policy::kHintPairs) Check(!decoded, "hint bypassed fresh image evidence");
      else Check(decoded && audit.Pairs() == policy::kHintPairs, "same layout did not reuse the validated reading");
      gpu.Submit();
    }
    // Two different outputs rotate on every draw. Their opposite encodings
    // must produce the same motion from one continuous sequence of pictures.
    audit = {};
    auto alternate = gpu.Texture(WIDTH, HEIGHT, format);
    auto transfer = gpu.CreateTextureTransfer(alternate.Get());
    for (size_t at = 0; at < raw.size(); at += sizeof(float)) {
      float value;
      std::memcpy(&value, raw.data() + at, sizeof(value));
      value = -value;
      std::memcpy(raw.data() + at, &value, sizeof(value));
    }
    upload(alternate.Get(), transfer, raw, WIDTH * stride);
    const auto before = gpu.serial;
    uint64_t key = 0, rejected = 0;
    for (UINT frame = 0; frame <= 2 * policy::kMinAuditPairs + 2; ++frame) {
      if (frame) std::swap(velocity, alternate);
      draw(frame);
      auto* output = record(101 + frame % 2, frame + 1, frame, frame == 2 ? before : gpu.serial);
      if (frame == 3) Check(audit.Pairs() == 1, "credited a late cost to a different candidate");
      Check(!audit.TakeRejection(key, rejected), "unproven is not rejected");
      if (frame < 2 * policy::kMinAuditPairs + 1) {
        Check(!output, "inherited another candidate's motion");
        gpu.Submit();
      } else {
        Check(output && audit.Pairs() == policy::kMinAuditPairs, "rotation lost progress");
        verify(output);
      }
    }
    audit.Discontinuity();
    draw(0);
    Check(!record(101, 1, 0, gpu.serial) && !audit.Pairs(), "cut retained alternating proof");
    gpu.Submit();
    // Nonzero unrelated motion fails on moving images. The completed
    // result belongs to that input even when the next command uses another.
    // The cut retained a soft hint, so rejection requires a real camera
    // translation. The top strip moves by (4, 2), the bottom by (-6, 4).
    auto witness = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32_FLOAT);
    auto transfer_z = gpu.CreateTextureTransfer(witness.Get());
    std::vector<float> surface(WIDTH * HEIGHT);
    std::fill_n(surface.begin(), surface.size() / 2, 1.f);
    upload(witness.Get(), transfer_z, surface, WIDTH * 4);
    renodx::addons::dlss5::temporal_backend::SceneMotionDx12 view{
        .camera = {1.f, 0.f, 20.f / WIDTH, -12.f / WIDTH, 0.f, 1.f, 4.f / HEIGHT, -8.f / HEIGHT}};
    bridge::MotionAlternates12 moving{
        .depth = {.resource = witness.Get(), .format = DXGI_FORMAT_R32_FLOAT,
                  .width = WIDTH, .height = HEIGHT, .reversed = true}, .camera = &view};
    const float wrong = 30.f;
    for (size_t at = 0; at < raw.size(); at += sizeof(float)) std::memcpy(raw.data() + at, &wrong, sizeof(wrong));
    upload(velocity.Get(), vectors, raw, WIDTH * stride);
    for (UINT frame = 1; frame <= policy::kRejectAuditPairs + 1; ++frame) {
      draw(frame);
      const bool last = frame > policy::kRejectAuditPairs;
      if (last) std::swap(velocity, alternate);
      Check(!record(last ? 102 : 101, frame + 1, frame, gpu.serial, &moving), "invalid field decoded");
      Check(audit.TakeRejection(key, rejected) == last, "wrong rejection timing");
      gpu.Submit();
    }
    Check(key == 101 && rejected == policy::kRejectAuditPairs + 1 && !audit.TakeRejection(key, rejected),
          "rejection did not identify its input exactly once");
    std::printf("%s BridgeMotion rotation=opposite-sign normalized=both late-rejection=original\n", evidence);
    audit = {};
    std::swap(velocity, alternate);
    bridge::MotionAlternates12 fields{.motion = {alternate.Get(), 102, format, WIDTH, HEIGHT}};
    bridge::MotionFeedback feedback;
    // Production supplies the previous real image across skipped Presents.
    // Even source tags never hit watch phase one on their own. Their stride
    // would also expire an alternative before it could be selected.
    const auto source = [=](UINT frame) -> uint64_t { return policy::kWatchEveryFrames - LAST - 1 + 100u * frame; };
    for (UINT frame = 0; frame <= LAST; ++frame) {
      draw(frame);
      Check(!record(101, source(frame), frame ? source(frame - 1) : 0, gpu.serial, &fields),
            "runner-up replaced the input before selection");
      gpu.Submit();
      audit.TakeFeedback(feedback);
      Check(feedback.accepted_motion == (frame == LAST ? 102u : 0u), "other motion comparison");
    }
    std::swap(velocity, alternate);
    draw(LAST + 1);
    auto* promoted = record(102, source(LAST + 1), source(LAST), gpu.serial);
    Check(promoted && audit.SelectedMotion() == 102 && audit.Pairs() == policy::kMinAuditPairs,
          "binding the selected alternative must restore its own proof");
    verify(promoted);
    Check(audit.TakeFeedback(feedback) && feedback.standing_motion == 102 && feedback.sequence == source(LAST + 1)
              && !audit.TakeFeedback(feedback), "one standing feedback per original input");
    draw(LAST + 2);
    Check(record(102, source(LAST + 2), source(LAST + 1), gpu.serial)
              && audit.PendingCosts(source(LAST + 2) % bridge::SLOT_COUNT) == 1,
          "watch uses the linked pictures, not the parity of their tags");
    gpu.Submit();
    Check(audit.HasPending() && !audit.CollectPending(gpu.serial - 1) && audit.CollectPending(gpu.serial)
              && !audit.HasPending() && !audit.CollectPending(gpu.serial),
          "poll only a completed comparison, exactly once without a new recording");
    Check(!record(102, source(LAST + 3), source(LAST + 3) - 1, gpu.serial), "unrelated previous tag decoded");
    gpu.Submit();

    // A depth-only pass votes on the same image's edge alignment. The
    // second field has real edges, the first is a constant depth surface.
    audit = {};
    auto plain = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32_FLOAT);
    auto bands = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32_FLOAT);
    auto one = gpu.CreateTextureTransfer(plain.Get());
    auto two = gpu.CreateTextureTransfer(bands.Get());
    std::vector<float> z(WIDTH * HEIGHT, .5f);
    upload(plain.Get(), one, z, WIDTH * 4);
    for (UINT i = 0; i < WIDTH * HEIGHT; ++i) {
      const UINT row = i / WIDTH / 2;
      const bool high = row >= 10 && row < 90 && ((row - 10) / 16) % 2 == 0;
      pixels[i] = high ? 0xffffffffu : 0xff000000u;
      z[i] = high ? .75f : .25f;
    }
    upload(bands.Get(), two, z, WIDTH * 4);
    upload(color.Get(), picture, pixels, WIDTH * 4);
    fields = {.depth = {plain.Get(), 201, DXGI_FORMAT_R32_FLOAT, WIDTH, HEIGHT},
              .other_depth = {bands.Get(), 202, DXGI_FORMAT_R32_FLOAT, WIDTH, HEIGHT}};
    for (UINT frame = 0; frame <= policy::kMinAuditPairs; ++frame) {
      if (frame == policy::kMinAuditPairs) fields.other_depth = {};
      Check(!record(0, frame + 1, frame, gpu.serial, &fields) && audit.SelectedDepth() == 201,
            "depth comparison replaced this frame's bound input");
      gpu.Submit();
      audit.TakeFeedback(feedback);
      Check(feedback.accepted_depth == (frame == policy::kMinAuditPairs ? 202u : 0u) && !feedback.accepted_motion,
            "depth selection without motion");
    }
    Check(audit.DepthRows(202).source == policy::FlipSource::eNone,
          "an accepted depth candidate is not yet a row verdict");
    // Continue the promoted target's own orientation votes, without M
    // or a second D. No generator or SDK consumes an invented direction.
    fields = {.depth = {bands.Get(), 202, DXGI_FORMAT_R32_FLOAT, WIDTH, HEIGHT}};
    for (UINT frame = policy::kMinAuditPairs; frame < policy::kMinOrientVotes; ++frame) {
      record(0, frame + 2, frame + 1, gpu.serial, &fields);
      gpu.Submit();
    }
    audit.CollectPending(gpu.serial);
    Check(audit.DepthRows(202).source == policy::FlipSource::eEdges && !audit.DepthRows(202).flipped,
          "promoted upright D keeps exactly its own evidence");
    for (UINT row = 0; row < HEIGHT / 2; ++row) {
      std::swap_ranges(z.begin() + row * WIDTH, z.begin() + (row + 1) * WIDTH,
                       z.begin() + (HEIGHT - row - 1) * WIDTH);
    }
    upload(plain.Get(), one, z, WIDTH * 4);
    fields = {.depth = {plain.Get(), 203, DXGI_FORMAT_R32_FLOAT, WIDTH, HEIGHT}};
    for (UINT frame = 0; frame < policy::kMinOrientVotes; ++frame) {
      record(0, frame + 2 + policy::kMinOrientVotes, frame + 1 + policy::kMinOrientVotes, gpu.serial, &fields);
      gpu.Submit();
    }
    Check(!audit.DepthRows(203).flipped && audit.CollectPending(gpu.serial)
              && audit.DepthRows(203).flipped && !audit.DepthRows(202).flipped, "mirrored D, independent of reverse Z");
    record(0, 2 * policy::kMinOrientVotes + 2, 2 * policy::kMinOrientVotes + 1, gpu.serial, &fields);
    gpu.Submit();
    Check(!audit.HasPending() && audit.DepthRows(203).flipped, "stable rows avoid a continuous readback");
    audit.Discontinuity();
    Check(audit.DepthRows(203).source == policy::FlipSource::eNone, "new generation forgets retired rows");
    std::printf("%s BridgeMotion dual=1 motion=promoted depth=edges-only rows=upright+mirrored\n", evidence);
  }
}
// Upstream live_compose_warp_test.cpp: a follower agrees with still
// and disagrees with the moving camera. Neither a whole-image proof nor
// treating X == 0 as an Unreal marker could recover these vertical vectors.
void CheckMovers(d3d12_test::Gpu& gpu, const char* evidence) {
  namespace backend = renodx::addons::dlss5::temporal_backend;
  auto color = gpu.Texture(WIDTH, HEIGHT);
  auto motion = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R16G16_FLOAT);
  auto depth = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32_FLOAT);
  auto picture = gpu.CreateTextureTransfer(color.Get());
  auto vectors = gpu.CreateTextureTransfer(motion.Get());
  auto z = gpu.CreateTextureTransfer(depth.Get());
  std::vector<uint32_t> pixels(WIDTH * HEIGHT), encoded(pixels.size());
  std::vector<float> values(pixels.size());
  for (UINT i = 0; i < WIDTH * HEIGHT; ++i) {
    const auto x = i % WIDTH;
    pixels[i] = (x & 4) ? 0xffffffffu : 0xff000000u;
    if (x >= 32 && x < 160) encoded[i] = UINT(XMConvertFloatToHalf(-4.f / HEIGHT)) << 16;
    // The selected half-size Z viewport starts in the right half. Padding
    // predicts no motion. A wrong origin cannot meet the camera-cost floor.
    // Forward Z of 1/3 predicts a 4 px shift. Mirroring it twice would
    // move exactly one stripe period (8 px) and give a cost of zero.
    values[i] = x >= WIDTH / 2 ? 1.f / 3.f : 0.f;
  }
  constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
  const auto upload = [&](auto* plane, auto& transfer, const auto& bytes) {
    gpu.Transition(plane, common, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(plane, transfer, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size() * 4, WIDTH * 4);
    gpu.Transition(plane, D3D12_RESOURCE_STATE_COPY_DEST, common);
  };
  upload(color.Get(), picture, pixels);
  upload(motion.Get(), vectors, encoded);
  upload(depth.Get(), z, values);

  bridge::MotionAudit12 audit;
  bridge::SceneProjection before, now;
  for (UINT i = 0; i < 16; i += 5) before.world_to_clip[i] = now.world_to_clip[i] = 1.;
  before.world_to_clip[2] = 24. / WIDTH;
  bridge::CameraHistory history;
  backend::SceneMotionDx12 camera, normalized;
  Check(!history.AdvanceRaw(before, 1, 0, camera.camera), "raw D camera baseline");
  auto resolved = history;
  Check(history.AdvanceRaw(now, 2, 1, camera.camera) && resolved.Advance(now, false, 2, 1, normalized.camera),
        "same camera pair for an original DSV and a normalized depth plane");
  const auto pixels_x = [](const auto& view, float depth) {
    return (view.camera[2] * depth + view.camera[3]) * WIDTH * .5f;
  };
  Check(std::abs(pixels_x(camera, 1.f / 3.f) - 4.f) < 1.e-5f
            && std::abs(pixels_x(normalized, 2.f / 3.f) - 4.f) < 1.e-5f,
        "one transform per depth domain gives the same camera motion");
  bridge::MotionAlternates12 inputs{.depth = {.resource = depth.Get(), .format = DXGI_FORMAT_R32_FLOAT,
      .width = WIDTH / 2, .height = HEIGHT, .state = common, .x = WIDTH / 2}};
  backend::SparseMotionDx12 sparse;
  const auto record = [&](UINT n) {
    auto* result = audit.Record(gpu.device.Get(), gpu.list.Get(), color.Get(), motion.Get(), 91, n, n - 1,
        n % bridge::SLOT_COUNT, gpu.serial, gpu.serial + 1, WIDTH, HEIGHT, common, common, DXGI_FORMAT_R16G16_FLOAT,
        ::scene_feed::engine_motion::Family::eFromSoftware, &sparse, &inputs);
    if (result) {
      Check(sparse.packed == motion.Get() && sparse.empty == backend::SparseMotionDx12::Empty::XY_ZERO
            && sparse.scale_x == -float(HEIGHT) && sparse.scale_y == -float(HEIGHT), "keep the proven sparse reading");
    }
    return result;
  };
  for (UINT n = 1; n <= policy::kMinMoverPairs + 2; ++n) {
    if (n == 3) inputs.camera = &camera;
    Check(!record(n), "missing camera cannot vote for the sparse reading");
    gpu.Submit();
  }
  auto* result = record(policy::kMinMoverPairs + 3);
  Check(result && audit.ByMovers() && !audit.Pairs(), "prove the sparse game reading beside the camera");
  auto copy = gpu.CreateTextureTransfer(result);
  gpu.Transition(result, common, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(result, copy);
  gpu.Transition(result, D3D12_RESOURCE_STATE_COPY_SOURCE, common);
  gpu.Submit();
  const auto bytes = gpu.ReadTexture(copy);
  std::array<uint16_t, 2> uv{};
  std::memcpy(uv.data(), bytes.data() + (80 * WIDTH + 100) * 4, 4);
  Check(XMConvertHalfToFloat(uv[0]) == 0.f && std::abs(XMConvertHalfToFloat(uv[1]) * HEIGHT - 4.f) < .01f, "valid vertical motion");
  // Submit just the adjacent seed and watch frames, with a gap between
  // windows. Only that pair contributes one more camera comparison.
  for (UINT window = 1; window <= policy::kWatchWindowPairs; ++window) {
    const auto n = window * policy::kWatchEveryFrames;
    record(n);
    gpu.Submit();
    Check(record(n + 1), "deliver sparse motion during watch");
    gpu.Submit();
  }
  inputs.camera = nullptr;
  Check(record(policy::kWatchEveryFrames * policy::kWatchWindowPairs + 2) && audit.ByMovers()
        && audit.WatchWindows() == 1, "watch sparse motion without a new camera gate");
  gpu.Submit();
  // Invert vertical stripes. Every vertical reading now costs exactly as
  // much as still. Only the frame with a measured translation can vote.
  audit = {};
  std::fill(encoded.begin(), encoded.end(), UINT(XMConvertFloatToHalf(-4.f / HEIGHT)) << 16);
  upload(motion.Get(), vectors, encoded);
  backend::SceneMotionDx12 still = camera;
  still.camera[2] = 0.f;
  for (UINT n = 1; n <= 5; ++n) {
    if (n > 1) {
      for (auto& pixel : pixels) pixel ^= 0x00ffffffu;
      upload(color.Get(), picture, pixels);
    }
    inputs.camera = n == 3 ? &still : n >= 4 ? &camera : nullptr;
    if (n == 5) inputs.depth = {};  // The transform alone cannot lend the last pair's depth.
    Check(!record(n), "neutral picture cannot prove a reading");
    gpu.Submit();
    if (n > 1) Check(audit.CollectPending(gpu.serial), "audit pair completed");
    Check(audit.Pairs() == (n >= 4 ? 1u : 0u), "camera movement belongs only to its own pair");
  }
  std::printf("%s BridgeMotion movers=proven watch=1 vertical=preserved depth=offset neutral=one-moving-pair\n", evidence);
}
}  // namespace

int main(int argc, char** argv) {
  try {
    bool debug = false, hardware = false;
    for (int i = 1; i < argc; ++i) {
      const std::string_view option(argv[i]);
      if (option == "--debug" && !debug) debug = true;
      else if (option == "--hardware" && !hardware) hardware = true;
      else throw std::runtime_error("Usage: fixture [--debug] [--hardware]");
    }
    const char* const evidence = hardware ? "NATIVE_GPU" : "WARP";
    if (debug) {
      Microsoft::WRL::ComPtr<ID3D12Debug> layer;
      Check(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer))), "D3D12 debug layer");
      layer->EnableDebugLayer();
    }
    d3d12_test::Gpu gpu(hardware, WIDTH, HEIGHT);
    CheckMovers(gpu, evidence);
    Exercise(gpu, DXGI_FORMAT_R16G16_FLOAT, evidence);
    Exercise(gpu, DXGI_FORMAT_R16G16_FLOAT, evidence, true);
    Exercise(gpu, DXGI_FORMAT_R32G32_FLOAT, evidence);
    Exercise(gpu, DXGI_FORMAT_R16G16_UNORM, evidence);
    Exercise(gpu, DXGI_FORMAT_R16G16B16A16_SNORM, evidence);
    Exercise(gpu, DXGI_FORMAT_R16G16B16A16_SNORM, evidence, false, true);
    Exercise(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, evidence);
    if (debug) {
      Microsoft::WRL::ComPtr<ID3D12InfoQueue> messages;
      Check(SUCCEEDED(gpu.device.As(&messages)), "D3D12 message queue");
      for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
        SIZE_T bytes = 0;
        Check(SUCCEEDED(messages->GetMessage(i, nullptr, &bytes)), "debug message size");
        std::vector<uint8_t> data(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(data.data());
        Check(SUCCEEDED(messages->GetMessage(i, message, &bytes)), "debug message");
        Check(message->Severity > D3D12_MESSAGE_SEVERITY_ERROR, message->pDescription);
      }
    }
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
  }
}
