/* Copyright (c) 2026 Michael Robles. SPDX-License-Identifier: MIT
 * CPU adaptation of MFG-Unlocker #267 tests/scene_feed/live_d3d12_warp_test.cpp
 * and tests/scene_feed/live_policy_tests.cpp (TestFsr2Constants). */
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>

#include "../temporal/scene_fsr2_receipt_dx12.hpp"
#include "../temporal/scene_taa_dx12.hpp"
#include "scene_program_camera_dx12_cases.hpp"

namespace {

namespace fsr = renodx::addons::dlss5::scene_feed::fsr2_dx12;
namespace shader12 = renodx::addons::dlss5::scene_feed::shader_dx12;
namespace db = renodx::addons::dlss5::scene_feed::database;
using db::Field;
using fsr::Binding;
using fsr::Match;
using fsr::Pass;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

// Resource pointers here are opaque identities. The real DX12 observer owns
// descriptor lookup, command list restoration and the contents of the output.
struct Recording {
  fsr::BuiltUpscaler chain;
  uint64_t serial = 1;
  unsigned probes = 0;
  bool standard = false;
  uintptr_t ids[12]{};
  ID3D12Resource* Id(unsigned index) { return reinterpret_cast<ID3D12Resource*>(&ids[index]); }

  static constexpr DXGI_FORMAT PICTURE = DXGI_FORMAT_R16G16B16A16_FLOAT;
  static constexpr auto UAV = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  static constexpr auto READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

  Binding color{Id(0), 1706, 960, PICTURE};
  Binding depth{Id(1), 1706, 960, DXGI_FORMAT_R32_FLOAT};
  Binding vectors{Id(2), 1706, 960, DXGI_FORMAT_R16G16_FLOAT};
  Binding luminance{Id(3), 1, 1, DXGI_FORMAT_R32G32_FLOAT, true, false, UAV};
  Binding dilated{Id(4), 1706, 960, DXGI_FORMAT_R16G16_FLOAT, true, false, UAV};
  Binding history{Id(5), 2560, 1440, PICTURE};
  Binding accumulated{Id(6), 2560, 1440, PICTURE, true, false, UAV};
  Binding output{Id(7), 2560, 1440, PICTURE, true, false, UAV};

  std::optional<Match> Record(Pass pass, std::span<const float> constants = {}) {
    bool rejected_other = true;
    auto result = chain.Dispatch(serial, pass, [&](auto accept) {
      ++probes;
      const float other[] = {0.25f, -0.5f, 1.0f, 0.0f};
      rejected_other = !accept(other);
      if (!constants.empty()) {
        fsr::ConstantLocation location;
        accept(constants, [&](bool) { return &location; });
        standard = location.standard;
      }
    });
    Check(rejected_other, "unrelated constant buffer");
    return result;
  }

  void Inputs(std::span<const Binding> extra = {}) {
    const auto start = probes;
    Binding earlier{Id(8), 1706, 960, PICTURE};
    Check(!Record({{&earlier, 1}, {&luminance, 1}, 1, 1}), "game exposure is not a match");
    Check(!Record({{&color, 1}, {&luminance, 1}, 1, 1}), "FSR pyramid is not a match");
    std::array<Binding, 4> reads{depth, vectors};
    for (size_t i = 0; i < extra.size(); ++i) {
      reads.at(i + 2) = extra[i];
    }
    Check(!Record({{reads.data(), 2 + extra.size()}, {&dilated, 1}, 214, 120}), "dilation is not a match");
    Check(start == probes, "no constant reads on pyramid or dilation");
  }

  void Accumulate(std::span<const float> constants = {}) {
    const Binding reads[] = {color, depth, dilated, history};
    Check(!Record({reads, {&accumulated, 1}, 320, 180, 1, {8, 8, 1}}, constants), "early replacement");
    chain.Transition(accumulated.resource, READ);
  }

  std::optional<Match> Sharpen(std::span<const float> constants = {}, uint32_t side = 16) {
    return Record({{&accumulated, 1}, {&output, 1}, 2560 / side, 1440 / side}, constants);
  }
};

void CheckRecognition() {
  static_assert(fsr::CpuUploadHeap(D3D12_HEAP_TYPE_UPLOAD) && fsr::CpuUploadHeap(static_cast<D3D12_HEAP_TYPE>(5)));
  static_assert(!fsr::CpuUploadHeap(D3D12_HEAP_TYPE_DEFAULT) && !fsr::CpuUploadHeap(D3D12_HEAP_TYPE_READBACK));
  Recording list;
  std::array<float, 64> modern{};
  modern[0] = std::bit_cast<float>(1280u);
  modern[1] = std::bit_cast<float>(720u);
  modern[2] = std::bit_cast<float>(1706u);
  modern[3] = std::bit_cast<float>(960u);
  modern[4] = std::bit_cast<float>(2560u);
  modern[5] = std::bit_cast<float>(1440u);
  modern[11] = std::bit_cast<float>(5u);
  modern[12] = -0.0001f;
  modern[13] = 0.1f;
  modern[16] = -0.375f;
  modern[17] = -0.0556f;
  modern[18] = 1.0f;
  modern[19] = -1.0f;
  modern[20] = modern[21] = 0.5f;
  modern[22] = 0.25f / 1280;
  modern[24] = 2.f;
  std::array<float, 64> legacy{};
  legacy[0] = modern[2];
  legacy[1] = modern[3];
  legacy[2] = modern[4];
  legacy[3] = modern[5];
  legacy[10] = 0.25f;
  legacy[11] = 0.1f;
  legacy[12] = -1.0001f;
  legacy[13] = -1.f;
  legacy[14] = -0.2f;
  legacy[22] = 0.5f;
  legacy[23] = -0.5f;
  legacy[24] = 1706.0f / 2560;
  legacy[25] = 960.0f / 1440;
  std::array<float, 64> custom{};
  custom[5] = fsr::policy::Halton(4, 2) - 0.5f;
  custom[6] = -(fsr::policy::Halton(4, 3) - 0.5f);
  custom[12] = 1.0f / 1706;
  custom[13] = 1.0f / 960;
  custom[14] = legacy[24];
  custom[15] = legacy[25];

  const Binding packed{list.Id(9), 1706, 960, DXGI_FORMAT_R16G16B16A16_SNORM};
  {
    Recording direct;
    auto program = std::make_shared<db::program::Bindings>();
    shader12::Targets fields{.program = program};
    program->pass = "fsr2-luminance";
    program->Get(Field::COLOR) = {.state = db::State::CONFIRMED, .slot = 1, .method = "shader.srv", .value = "srv"};
    fields.View(1, 1, direct.color.format, false);
    const std::array pictures{direct.history, direct.color};
    direct.Record({.reads = pictures, .writes = {&direct.luminance, 1}, .targets = &fields});
    program->pass = "fsr2-reconstruct";
    program->Get(Field::DEPTH) = {.state = db::State::CONFIRMED, .slot = 2, .method = "shader.srv", .value = "srv"};
    program->Get(Field::MOTION) = {.state = db::State::CONFIRMED, .slot = 3, .method = "shader.srv", .value = "srv.xy.uv++"};
    fields.View(2, 2, direct.depth.format, false);
    fields.View(3, 3, direct.vectors.format, false);
    const std::array guides{Binding{direct.Id(9), 1706, 960, direct.depth.format},
                            Binding{direct.Id(10), 1706, 960, direct.vectors.format}, direct.depth, direct.vectors};
    direct.Record({.reads = guides, .writes = {&direct.dilated, 1}, .targets = &fields});
    program->pass = "fsr2-accumulate";
    program->Get(Field::PASS) = {.state = db::State::CONFIRMED, .slot = 2, .method = "shader.output", .value = "uav"};
    program->Get(Field::SR) = {.state = db::State::CONFIRMED, .slot = 2, .method = "shader.root-cbv",
                               .value = "fsr2", .words = {2, 0}, .count = 2};
    fields.View(2, 1, direct.output.format, true);
    fields.Constant(8, 2, 3);
    const std::array writes{direct.accumulated, direct.output};
    auto result = direct.Record({pictures, writes, 320, 180, 1, {8, 8, 1}, true, &fields}, modern);
    Check(result && result->guides_only && result->depth.resource == direct.depth.resource
              && result->motion.resource == direct.vectors.resource && result->output.resource == direct.output.resource
              && result->numbers.layout == 21 && result->numbers.renderWidth == 1280 && result->numbers.frame_index == 5,
          "explicit FSR2 inputs, root constants and final accumulation cannot depend on RCAS");
    fsr::ConstantSites sites;
    unsigned probes = 0;
    sites.Read(0, 4, [](size_t i) { return i; }, [&](size_t index, auto) {
      ++probes;
      return index == 3;
    }, fields.fsr);
    Check(probes == 1, "confirmed root source must be tried without unrelated probes");

    // An SDK size field can locate the CBV without proving that this
    // engine presents accumulation directly instead of sharpening it.
    auto sharpened = std::make_shared<db::program::Bindings>();
    sharpened->pass = "fsr2-accumulate";
    sharpened->Get(Field::PASS) = program->Get(Field::PASS);
    auto& size = sharpened->Get(Field::DIMENSIONS);
    size = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
            .value = "uint2", .words = {0, 0}, .count = 2};
    shader12::Targets cbv{.program = sharpened};
    cbv.View(2, 1, direct.accumulated.format, true);
    cbv.Constant(0, UINT32_MAX, 3);
    Recording rcas;
    rcas.Inputs();
    const std::array images{rcas.output, rcas.accumulated};
    Check(!rcas.Record({pictures, images, 320, 180, 1, {8, 8, 1}, false, &cbv}, legacy)
              && rcas.Sharpen().has_value(), "a located SDK field changed RCAS ownership");
    Check(cbv.fsr == 3, "a confirmed FSR2 render size failed to prioritize its upload");
    size.state = db::State::LEARNING;
    shader12::Targets learning{.program = sharpened};
    learning.Constant(0, UINT32_MAX, 3);
    Check(learning.fsr == UINT32_MAX, "an unconfirmed field claimed the SDK header");

    // A missing pyramid does not prevent a named prepare-input pass
    // following a named reconstruction pass from supplying its picture.
    program->pass = "fsr2-reconstruct";
    fields.motion = UINT32_MAX;
    direct.Record({.reads = guides, .writes = {&direct.dilated, 1}, .targets = &fields});
    program->pass = "fsr2-prepare";
    direct.Record({.reads = pictures, .targets = &fields});
    program->pass = "fsr2-accumulate";
    result = direct.Record({pictures, writes, 320, 180, 1, {8, 8, 1}, true, &fields}, modern);
    Check(result && result->depth.resource == direct.depth.resource && !result->motion.resource,
          "independent named depth with unresolved FSR motion");

    // Neither translation dispatch owns an FSR output. Attribute each
    // guide only through the actual consumer view, even among lookalikes.
    enum class Loss { NONE, OVERWRITE, RECYCLE, ALIAS };
    const auto converted = [&](bool engine, Loss loss) {
      auto translate = std::make_shared<db::program::Bindings>();
      translate->pass = engine ? "velocity-conversion" : "fsr2-motion";
      translate->GetWrite(Field::MOTION) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.uav", .value = "uav"};
      translate->Get(Field::MOTION) = {.state = db::State::CONFIRMED, .slot = 1, .method = "shader.srv", .value = "srv"};
      shader12::Targets origin{.program = translate};
      origin.View(1, 1, DXGI_FORMAT_R16G16_UNORM, false);
      origin.View(0, 0, DXGI_FORMAT_R16G16_FLOAT, true);
      auto converted_motion = direct.vectors;
      converted_motion.state = Recording::UAV;
      converted_motion.allocation = 17;
      Check(origin.motion == 1 && origin.next_motion == 0 && origin.output == UINT32_MAX
                && !direct.Record({.writes = {&converted_motion, 1}, .targets = &origin}),
            "u0 motion must not replace t1 or become a presented output");
      if (loss == Loss::OVERWRITE) direct.chain.Write(converted_motion.resource);
      if (loss == Loss::ALIAS) {
        direct.chain.Alias(converted_motion.resource, nullptr, [](auto*) { return ::scene_feed::order::Placement{}; });
      }
      auto inputs = guides;
      inputs[3].allocation = loss == Loss::RECYCLE ? 18 : 17;
      fields.depth = UINT32_MAX;
      if (engine) {
        inputs[2].width = 2560;
        inputs[2].height = 1440;
        fields.depth = 2;
      } else {
        translate->pass = "fsr2-depth";
        translate->GetWrite(Field::MOTION) = {};
        translate->GetWrite(Field::DEPTH) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.uav", .value = "uav"};
        origin = {.program = translate};
        origin.View(0, 0, direct.depth.format, true);
        Check(!direct.Record({.writes = {&direct.depth, 1}, .targets = &origin}), "u0 depth is not a display image");
      }
      program->pass = engine ? "fsr2-luminance" : "fsr2-color";
      direct.Record({.reads = pictures, .writes = {&direct.luminance, 1}, .targets = &fields});
      program->pass = "fsr2-reconstruct";
      direct.Record({.reads = inputs, .writes = {&direct.dilated, 1}, .targets = &fields});
      program->pass = "fsr2-accumulate";
      return direct.Record({pictures, writes, 320, 180, 1, {8, 8, 1}, true, &fields}, modern);
    };
    for (bool engine : {false, true}) {
      const auto located = converted(engine, Loss::NONE);
      Check(located && located->motion.resource == direct.vectors.resource && located->motion.state == Recording::READ
                && located->depth.resource == direct.depth.resource && located->depth.width == (engine ? 2560u : 1706u)
                && located->numbers.scaleY == modern[19] && located->numbers.renderWidth == 1280,
            "written guides require a live SRV, the effective viewport and the SDK's motion scale");
      for (const auto loss : {Loss::OVERWRITE, Loss::RECYCLE, Loss::ALIAS}) {
        const auto invalid = converted(engine, loss);
        Check(invalid && !invalid->motion.resource && invalid->depth.resource == direct.depth.resource,
              "overwritten or recycled translation should retire only that UAV");
      }
    }
  }
  for (auto format : {DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R16G16_SNORM,
                      DXGI_FORMAT_R16G16B16A16_SNORM}) {
    list.vectors.format = format;
    if (format == packed.format) {
      list.Inputs();
    } else {
      list.Inputs({&packed, 1});
    }
    list.Accumulate(modern);
    list.chain.Transition(list.depth.resource, D3D12_RESOURCE_STATE_DEPTH_READ);
    auto match = list.Sharpen();
    Check(match && !list.chain.Active() && match->color.resource == list.color.resource
          && match->motion.resource == list.vectors.resource && match->motion.format == format
          && match->depth.resource == list.depth.resource && match->depth.state == D3D12_RESOURCE_STATE_DEPTH_READ
          && match->accumulated.state == Recording::READ && match->output.resource == list.output.resource
          && match->output.state == Recording::UAV, "wrong input identities, view, state or output");
    const auto& numbers = match->numbers;
    Check(numbers.layout == 21 && numbers.renderWidth == 1280 && numbers.renderHeight == 720
          && numbers.jitterX == modern[16] && numbers.jitterY == modern[17] && numbers.scaleY == -1.0f
          && numbers.frame_index == 5 && numbers.jittered_motion && numbers.pre_exposure == 2.f && match->reversed == true
          && numbers.jitter_cancellation && (*numbers.jitter_cancellation)[0] == modern[22]
          && (*numbers.jitter_cancellation)[1] == modern[23]
          && match->color.width == 1706 && match->output.width == 2560, "2.1+ viewport and cached constants");
    ++list.serial;
  }

  list.Inputs({&packed, 1});
  list.Accumulate(modern);
  Check(!list.Sharpen(), "two distinct four-channel candidates are ambiguous");
  ++list.serial;
  list.vectors.format = DXGI_FORMAT_R16G16_FLOAT;
  list.Inputs();
  list.Accumulate(modern);
  auto match = list.Sharpen(legacy);
  Check(match && list.standard && match->numbers.layout == 20 && match->numbers.jitterX == 0.25f
        && match->numbers.frame_index == 0 && !match->numbers.jittered_motion && match->reversed == false
        && match->numbers.jitter_cancellation == std::array<float, 2>{}
        && match->numbers.scaleX == 0.5f, "prefer FSR 2.0 constants bound at sharpening");

  // An aligned 2.0 header. Clip jitter is immediately followed by a pair
  // matching the image ratio. That incidental pair must not set MV scale.
  auto aligned = legacy;
  aligned[10] = fsr::policy::Halton(16, 2) - .5f;
  aligned[11] = fsr::policy::Halton(16, 3) - .5f;
  aligned[12] = -2.f * aligned[10] / 1706;
  aligned[13] = 2.f * aligned[11] / 960;
  aligned[14] = aligned[26] = legacy[24];
  aligned[15] = aligned[27] = legacy[25];
  aligned[16] = .0001f;
  aligned[17] = -.9999f;
  aligned[18] = .1f;
  aligned[22] = aligned[23] = 1.f;
  aligned[24] = 1.f / 1706;
  aligned[25] = 1.f / 960;
  aligned[28] = aligned[29] = 1.f;
  list.Inputs();
  list.Accumulate(aligned);
  match = list.Sharpen();
  Check(match && match->numbers.scaleX == aligned[24] && match->numbers.scaleY == aligned[25]
        && match->numbers.jitterX == aligned[10] && match->numbers.jitterY == aligned[11]
        && match->reversed == true && !match->numbers.jittered_motion, "aligned constant fields");
  aligned[14] = aligned[15] = 0.f;
  aligned[7] = std::bit_cast<float>(1u);
  aligned[18] = 0.f;
  list.Inputs();
  list.Accumulate(aligned);
  match = list.Sharpen();
  Check(match && match->numbers.frame_index == 1 && !match->reversed && match->numbers.scaleX == aligned[24],
        "missing projection information does not invalidate motion or depth");

  fsr::History history;
  auto values = match->numbers;
  Check(history.Advance(1, values), "start of FSR history");
  values.frame_index = 2;
  Check(!history.Advance(1, values, 8, 11), "other windows do not advance the FSR counter");
  values.frame_index = 4;
  Check(history.Advance(1, values), "missed FSR evaluation");
  values.frame_index = 0;
  Check(history.Advance(1, values), "engine reset");
  values.frame_index.reset();
  Check(history.Advance(2, values, 2, 8) && !history.Advance(2, values, 2, 9)
        && history.Advance(2, values, 3, 10), "custom layout follows its application output");
  Check(!history.Advance(2, values), "missing output metadata is not a conflict");

  list.Inputs();
  list.Accumulate();
  const auto initial = list.probes;
  for (int i = 0; i < 5; ++i) {
    list.Record({{}, {}, 1, 1});
  }
  Check(list.probes == initial + 3, "constant sampling is bounded after accumulation");
  match = list.Sharpen(custom);
  Check(match && !list.standard && !match->numbers.layout && match->numbers.scaleX == custom[12]
        && match->numbers.jitterY == custom[6], "engine-specific constant layout");
  fsr::ConstantLocation place;
  Check(fsr::Decode(custom, list.color, list.output, &place).found && place.jitter == 5 && place.scale == 12,
        "custom discovery retains only live vector and jitter offsets");
  auto moving = custom;
  moving[5] = fsr::policy::Halton(6, 2) - .5f;
  moving[6] = fsr::policy::Halton(6, 3) - .5f;
  moving[12] = -moving[12];
  const auto changed = fsr::Decode(moving, list.color, list.output, &place);
  Check(changed.found && changed.jitterX == moving[5] && changed.scaleX == moving[12] && !changed.frame_index,
        "direct custom read measures the new frame without inventing an SDK clock");
  moving[1] = moving[5];
  moving[2] = moving[6];
  moving[5] = moving[6] = 0.f;
  Check(fsr::Decode(moving, list.color, list.output, &place).found && place.jitter == 1,
        "moved custom jitter recovers through the original finder");
  Check(fsr::Decode(legacy, list.color, list.output, &place).frame_index == 0 && place.standard && !place.scale,
        "a standard frame counter and reset take priority over custom offsets");
  place = {.jitter = UINT32_MAX, .scale = UINT32_MAX};
  Check(fsr::Decode(custom, list.color, list.output, &place).found && place.jitter == 5 && place.scale == 12,
        "invalid external offsets fall back to discovery");
  custom[5] = 0.2222f;
  list.Inputs();
  list.Accumulate(custom);
  Check(!list.Sharpen(), "arbitrary ratio without FSR jitter");
  auto wrong = modern;
  wrong[4] = std::bit_cast<float>(2561u);
  list.Inputs();
  list.Accumulate(wrong);
  Check(!list.Sharpen(wrong), "mismatched output width");
  list.Inputs();
  list.Accumulate(modern);
  Check(!list.Sharpen({}, 8) && !list.Sharpen(modern), "first consumer is not RCAS");

  const auto placement = [&](ID3D12Resource* resource) -> ::scene_feed::order::Placement {
    if (resource == list.depth.resource) return {&list, 32, 16};
    if (resource == list.Id(10)) return {&list, 48, 16};
    if (resource == list.Id(11)) return {&list, 40, 16};
    return {};
  };
  list.Inputs();
  list.Accumulate(modern);
  list.chain.Alias(nullptr, nullptr, placement);
  list.chain.Alias(nullptr, list.Id(10), placement);
  list.chain.Write(list.dilated.resource);
  Check(list.Sharpen().has_value(), "unrelated alias or write discarded a match");
  list.Inputs();
  list.Accumulate(modern);
  list.chain.Alias(nullptr, list.Id(11), placement);
  match = list.Sharpen();
  Check(match && !match->depth.resource && match->motion.resource == list.vectors.resource
        && match->numbers.scaleY == modern[19] && match->output.resource == list.output.resource,
        "depth memory reused, motion and game output preserved");
  auto* final_image = list.depth.resource;
  list.chain.Alias(nullptr, list.Id(10), placement, &final_image);
  list.chain.Alias(nullptr, list.Id(9), placement, &final_image);
  Check(final_image == list.depth.resource, "adjacent or unknown placement leaves the output intact");
  list.chain.Alias(nullptr, list.Id(11), placement, &final_image);
  Check(!final_image, "overlapping allocation retires the output after FSR2 completed");
  list.Inputs();
  list.Accumulate(modern);
  list.chain.Alias(list.vectors.resource, nullptr, placement);
  // A later exposure pass cannot restart a chain that already accumulated.
  list.Record({{&list.color, 1}, {&list.luminance, 1}, 1, 1});
  match = list.Sharpen();
  Check(match && !match->motion.resource && match->depth.resource == list.depth.resource
        && match->reversed == true && match->numbers.jitterX == modern[16], "vector alias keeps depth");
  list.Inputs();
  list.Accumulate();
  list.Record({{}, {&list.color, 1}, 1, 1});
  match = list.Sharpen(modern);
  Check(match && !match->color.resource && match->motion.resource == list.vectors.resource
        && match->depth.resource == list.depth.resource && match->numbers.renderWidth == 1280,
        "overwritten color preserves both guides and the extent for late constants");
  list.Inputs();
  list.Accumulate(modern);
  list.chain.Write(list.vectors.resource);
  list.chain.Write(list.depth.resource);
  match = list.Sharpen();
  Check(match && !match->motion.resource && !match->depth.resource && match->output.resource == list.output.resource,
        "the original sharpening output is still identified when both guides were overwritten");
  list.Inputs();
  list.chain.Write(list.depth.resource);
  list.Accumulate(modern);
  Check(!list.Sharpen(), "an interrupted input chain cannot establish accumulation");
  list.Inputs();
  list.Accumulate(modern);
  list.chain.Write(list.accumulated.resource);
  Check(!list.Sharpen(), "overwritten intermediate");
  list.Inputs();
  list.Accumulate(modern);
  ++list.serial;
  Check(!list.Sharpen(), "previous command recording");
  list.Inputs();
  list.Accumulate(modern);
  list.chain.Reset();
  Check(!list.Sharpen(), "crossed command list recordings");
  list.Inputs();
  list.Accumulate(modern);
  Check(list.Sharpen().has_value(), "fresh chain did not recover");
}

// Upstream live_d3d12_warp_test.cpp's temporal feedback, a second UAV
// history and an intervening post-process. Identities stay opaque here.
void CheckTemporalPath() {
  namespace taa = renodx::addons::dlss5::scene_feed::taa_dx12;
  Recording resources;
  resources.depth.depth_target = true;
  taa::DisplayPath path;
  taa::PassSize seen;
  path.Begin(1);
  const auto run = [&](uint32_t index, bool auxiliary, bool show, bool submit = true, bool recreate = false) {
    taa::Batch recording;
    auto history = resources.accumulated;
    auto next = resources.accumulated;
    history.resource = resources.Id(8 + (index & 1));
    history.state = Recording::READ;
    history.allocation = recreate ? 9 : 8;
    next.allocation = 8;
    next.resource = resources.Id(8 + ((index + 1) & 1));
    const std::array inputs{resources.color, resources.vectors, resources.depth, history};
    const std::array outputs{next, resources.output};
    for (auto image : {resources.color, resources.vectors, resources.depth}) {
      recording.Write(taa::Identity(image.resource));
    }
    const auto current = path.Observe(recording, 1234,
        {inputs, std::span(outputs).first(auxiliary ? 2 : 1), 320, 180, 1, {8, 8, 1}});
    const auto displayed = taa::Identity(resources.Id(11));
    taa::graph::Step post;
    post.kind = taa::graph::Kind::Pixel;
    post.Read(taa::Identity(show ? outputs[auxiliary ? 1 : 0].resource : resources.color.resource));
    post.Write(displayed);
    recording.trace.Record(post);
    recording.Write(displayed);
    if (submit) {
      path.Submit(recording);
      path.Finish(displayed, &seen);
    }
    return current;
  };
  for (uint32_t i = 0; i < 5; ++i) {
    Check(!run(i, true, false) && !seen.width, "off-screen temporal pass offered");
  }
  Check(!run(5, true, true, false), "unsubmitted list unexpectedly acquired the display");
  run(5, true, true);
  run(6, true, true);
  auto offer = run(7, true, true);
  Check(seen.width == resources.color.width && seen.height == resources.color.height && seen.depth
            && seen.output_width == resources.output.width && seen.output_height == resources.output.height,
        "executed displayed pass exposes both extents before replacement");
  Check(offer && offer->replaceable && offer->auxiliary && !offer->phase
            && offer->output.resource == resources.output.resource && offer->depth.resource == resources.depth.resource
            && offer->motion.resource == resources.vectors.resource,
        "TAA did not follow the displayed UAV beside history");
  path.Begin(2);
  Check(!run(8, false, true), "stale temporal ownership after Scene Feed cycle");
  run(9, false, true);
  run(10, false, true);
  path.SetFamily(taa::Family::eUnreal4);
  offer = run(11, false, true);
  Check(offer && offer->replaceable && !offer->auxiliary && offer->family == taa::Family::eUnreal4,
        "single-UAV feedback did not recover with the engine profile");
  Check(!run(12, false, true, true, true), "reallocated feedback reused its previous address");
}

void CheckLearningInputs() {
  namespace taa = renodx::addons::dlss5::scene_feed::taa_dx12;
  Recording images;
  images.depth.depth_target = true;
  auto hint = std::make_shared<db::program::Bindings>();
  hint->pass = "taa";
  hint->layout = 72;
  const auto learned = [](uint32_t slot, const char* value = "srv") {
    return db::program::Binding{.state = db::State::LEARNING, .slot = slot, .method = "shader.srv", .value = value};
  };
  hint->Get(Field::COLOR) = learned(1);    // This register actually carries motion.
  hint->Get(Field::HISTORY) = learned(2);  // The actual DSV.
  hint->Get(Field::DEPTH) = learned(3);    // An unrelated floating-point image.
  hint->Get(Field::MOTION) = learned(4, "srv.xy.ndc+-.current");
  taa::DisplayPath path;
  unsigned frame = 0;
  bool two_depths = false;
  const auto observe = [&](DXGI_FORMAT format, bool drawn) {
    taa::Batch list;
    auto old = images.history, next = images.output;
    old.resource = images.Id(8 + (frame & 1));
    next.resource = images.Id(8 + (++frame & 1));
    Binding scalar{images.Id(10), images.color.width, images.color.height, DXGI_FORMAT_R32_FLOAT};
    scalar.depth_target = two_depths;
    const Binding vector{images.Id(11), images.color.width, images.color.height, format};
    const std::array inputs{images.color, images.vectors, images.depth, scalar, vector, old};
    shader12::Targets slots{.program = hint};
    if (two_depths) list.Write(taa::Identity(scalar.resource));
    for (uint32_t i = 0; i < inputs.size(); ++i) {
      slots.View(i, i, inputs[i].format, false);
      if (i < 3 || (i == 3 && !two_depths) || (i == 4 && drawn)) list.Write(taa::Identity(inputs[i].resource));
    }
    auto found = path.Observe(list, 452, {inputs, {&next, 1}, 320, 180, 1, {8, 8, 1}, false, &slots});
    path.Submit(list);
    path.Finish(taa::Identity(next.resource));
    return found;
  };
  const auto identify = [&](uint64_t generation, DXGI_FORMAT format, bool drawn) {
    path.Begin(generation);
    for (unsigned i = 0; i < 4; ++i) observe(format, drawn);
    return observe(format, drawn);
  };
  auto result = identify(1, DXGI_FORMAT_R16G16_SNORM, true);
  Check(result && result->motion.resource == images.vectors.resource && result->depth.resource == images.depth.resource
            && result->color.resource == images.color.resource,
        "learning registers suppressed the actual depth, scene or higher-ranked velocity");
  result = identify(2, images.vectors.format, false);
  Check(result && result->motion.resource == images.vectors.resource,
        "a learning hint selected an unwritten texture");
  result = observe(images.vectors.format, true);
  Check(result && result->motion.resource == images.vectors.resource,
        "a learning hint displaced the established display path");
  result = identify(3, images.vectors.format, true);
  Check(result && result->motion.resource == images.Id(11) && !result->motion_encoding.Direct(),
        "equally ranked current candidates should prefer a hint without asserting its encoding");
  two_depths = true;
  result = observe(images.vectors.format, true);
  Check(result && result->depth.resource == images.depth.resource, "a hint displaced the established depth view");
  hint->Get(Field::MOTION) = learned(4, "srv.yz.ndc+-.current");
  images.vectors.format = DXGI_FORMAT_R16G16B16A16_SNORM;
  result = identify(4, images.vectors.format, true);
  Check(result && result->depth.resource == images.Id(10) && result->motion.resource == images.Id(11)
            && !result->motion_encoding.ShaderFlags(), "learning can prioritize comparable images but cannot set channel flags");
}

void CheckUavRelations() {
  namespace taa = renodx::addons::dlss5::scene_feed::taa_dx12;
  const auto srv = [](uint32_t slot) {
    return db::program::Binding{.state = db::State::CONFIRMED, .slot = slot, .method = "shader.srv", .value = "srv"};
  };
  const auto uav = [](uint32_t slot, bool output = false) {
    return db::program::Binding{.state = db::State::CONFIRMED, .slot = slot,
                                .method = output ? "shader.output" : "shader.uav", .value = "uav"};
  };
  Recording images;
  auto program = std::make_shared<db::program::Bindings>();
  program->pass = "taa";
  program->Get(Field::HISTORY) = srv(5);
  program->GetWrite(Field::HISTORY) = uav(0);
  program->Get(Field::PASS) = uav(3, true);
  shader12::Targets taa_slots{.program = program};
  taa_slots.View(0, 1, images.history.format, true);
  taa_slots.View(5, 0, images.history.format, false);
  taa_slots.View(3, 0, images.output.format, true);
  Check(taa_slots.history == 0 && taa_slots.next_history == 1 && taa_slots.output == 0,
        "previous history t5, next history u0 and output u3 must stay distinct");
  taa::DisplayPath path;
  path.Begin(7);
  taa::Batch batch;
  const std::array taa_writes{images.output, images.accumulated};
  path.Observe(batch, 72, {.reads = {&images.history, 1}, .writes = taa_writes, .targets = &taa_slots});
  using Role = taa::Production::Role;
  Check(batch.produced.at(taa::Identity(images.accumulated.resource)).role == Role::HISTORY
            && batch.produced.at(taa::Identity(images.output.resource)).role == Role::OTHER,
        "an auxiliary history must not assign the display target");
  batch.Write(taa::Identity(images.accumulated.resource));
  Check(batch.produced.at(taa::Identity(images.accumulated.resource)).role == Role::OTHER, "history survived overwrite");
  batch.Reset();

  auto dilation = std::make_shared<db::program::Bindings>();
  dilation->pass = "tsr-dilate";
  dilation->Get(Field::DEPTH) = srv(0);
  shader12::Targets head{.program = dilation, .depth = 0};
  const Pass first{.reads = {&images.depth, 1}, .writes = {&images.dilated, 1}, .targets = &head};
  auto other_depth = images.depth, other_velocity = images.dilated;
  other_depth.resource = images.Id(8);
  other_velocity.resource = images.Id(9);
  path.Observe(batch, 73, first);
  path.Observe(batch, 73, {.reads = {&other_depth, 1}, .writes = {&other_velocity, 1}, .targets = &head});
  program->pass = "tsr-rejectshading";
  program->Get(Field::PASS) = {};
  program->GetWrite(Field::HISTORY) = {};
  program->GetWrite(Field::COLOR) = uav(4);
  shader12::Targets reject{.program = program};
  reject.View(4, 0, images.color.format, true);
  const Pass shade{.reads = {&images.dilated, 1}, .writes = {&images.color, 1}, .targets = &reject};
  Check(shade.TsrIntermediate() == &images.color && reject.output == UINT32_MAX, "composited color u4");
  path.Observe(batch, 74, shade);
  path.Submit(batch);
  batch.Reset();
  program->pass = "tsr-update";
  program->Get(Field::COLOR) = srv(0);
  program->GetWrite(Field::COLOR) = {};
  program->GetWrite(Field::HISTORY) = uav(0);
  shader12::Targets update{.program = program, .color = 0};
  update.View(0, 0, images.history.format, true);
  const std::array update_reads{images.color, other_velocity};
  const Pass make_history{.reads = update_reads, .writes = {&images.history, 1}, .targets = &update};
  Check(make_history.TsrIntermediate() == &images.history && update.output == UINT32_MAX, "TSR history u0");
  path.Observe(batch, 75, make_history);
  program->pass = "tsr-resolve";
  program->Get(Field::HISTORY) = srv(0);
  program->GetWrite(Field::HISTORY) = {};
  program->Get(Field::PASS) = uav(0, true);
  shader12::Targets resolve{.program = program, .history = 0, .output = 0};
  const std::array resolve_reads{images.history, other_velocity};
  path.Observe(batch, 76, {.reads = resolve_reads, .writes = {&images.output, 1}, .targets = &resolve});
  path.Submit(batch);
  batch.Reset();
  Check(!path.Finish(taa::Identity(images.output.resource)), "TSR relay is not a replacement receipt");
  const auto discovered = path.Observe(batch, 73, first);
  Check(discovered && discovered->guides_only && discovered->depth.resource == images.depth.resource,
        "the actual color and history chain must beat unrelated same-format reads across lists");
}

void CheckProgramBindings() {
  namespace taa = renodx::addons::dlss5::scene_feed::taa_dx12;
  {
    auto scene = std::make_shared<db::program::Bindings>();
    scene->pass = "scene-read";
    auto& plane = scene->Get(Field::DEPTH);
    plane = {.state = db::State::LEARNING, .slot = 39, .method = "shader.srv.space",
             .value = "srv", .words = {39, 36}, .count = 2};
    shader12::Targets bound{.program = scene};
    bound.View(39, 1, DXGI_FORMAT_R32_FLOAT, false);
    auto read = bound.SpacedDepth();
    Check(!read.direct && !taa::GuideShader(bound) && bound.depth == UINT32_MAX
              && read.Offset(36, 4, 96) == 35 && read.Offset(36, 4, 35) == UINT32_MAX
              && read.Offset(0, 4, 96) == UINT32_MAX && read.Offset(36, 40, UINT32_MAX) == UINT32_MAX
              && read.Fits(DXGI_FORMAT_R32_FLOAT) && !read.Fits(DXGI_FORMAT_R32_UINT),
          "a learned space-qualified depth must match only its own register range and depth plane");
    plane.state = db::State::CONFIRMED;
    Check(bound.SpacedDepth().direct && taa::GuideShader(bound), "confirmed spaced depth did not enter the guide reader");
    plane.method = "shader.srv";
    plane.count = 1;
    bound.View(39, 2, DXGI_FORMAT_R32_FLOAT, false);
    Check(!bound.SpacedDepth().space && bound.depth == 2, "old space-zero SRV binding changed");
  }
  auto index = std::make_shared<db::program::Index>();
  auto& program = index->Add(db::Api::DX12, false, db::program::Hash::FNV32, 0x87654321);
  program.pass = "taa";
  program.layout = 68;
  const auto source = [&](Field field, uint32_t slot, DXGI_FORMAT format, const char* value = "srv") {
    program.Get(field) = {.state = db::State::CONFIRMED, .slot = slot, .format = static_cast<uint32_t>(format),
                          .method = "shader.srv", .value = value};
  };
  Recording resources;
  auto color = resources.color;
  auto depth = resources.depth;
  auto motion = resources.vectors;
  motion.format = DXGI_FORMAT_R16G16B16A16_SNORM;
  source(Field::DEPTH, 1, depth.format);
  source(Field::COLOR, 2, color.format);
  source(Field::HISTORY, 3, resources.history.format);
  source(Field::MOTION, 4, motion.format, "srv.xy.ndc+-.current");
  program.Get(Field::PASS) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.output", .value = "rtv"};
  program.Get(Field::JITTER) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.cbv", .value = "ndc-+",
                                .words = {0, 168}, .count = 2};
  program.Get(Field::DIMENSIONS) = {.state = db::State::CONFIRMED, .slot = 4, .method = "shader.root-cbv",
                                    .value = "float2", .words = {4, 96, 80}, .count = 3};
  program.Get(Field::RESET) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.cbv", .value = "counter",
                               .words = {0, 20}, .count = 2};
  program.Get(Field::CAMERA) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.cbv", .value = "clip-to-prev",
                                .words = {0, 192}, .count = 2};
  db::program::Publish(index);
  const auto tag = db::program::Identify(db::Api::DX12, false, nullptr, 0, 0, 0x87654321);
  shader12::Targets targets{.program = db::program::Read(tag)};
  Check(targets.Temporal(), "matching PS program missing");
  targets.View(UINT32_MAX, 0, motion.format, false);
  targets.View(1, 1, DXGI_FORMAT_R16G16_FLOAT, false);
  targets.View(0, 0, color.format, true);
  Check(targets.depth == UINT32_MAX && targets.output == UINT32_MAX && targets.motion == UINT32_MAX,
        "space, view or output kind crossed");
  // Real descriptors need not appear in register order. A depth copy
  // need not have been a DSV and another image can have higher MV rank.
  targets.View(4, 0, motion.format, false);
  targets.View(2, 1, color.format, false);
  targets.View(3, 2, color.format, false);
  targets.View(1, 3, depth.format, false);
  targets.View(0, 1, color.format, true, true);
  targets.Constant(0, 4, 2);
  taa::DisplayPath path;
  path.Begin(1);
  const auto run = [&](unsigned frame, bool pixel, const shader12::Targets& active) {
    const auto prior = frame & 1;
    auto history = resources.history;
    history.resource = resources.Id(8 + prior);
    auto next = resources.output;
    next.resource = resources.Id(8 + (1 - prior));
    const std::array reads{motion, color, history, depth, resources.dilated,
                           Binding{resources.Id(10), color.width, color.height, color.format}};
    const std::array writes{resources.accumulated, next};
    taa::Batch batch;
    for (uint32_t i : {0u, 1u, 3u, 4u, 5u}) batch.Write(taa::Identity(reads[i].resource));
    auto offer = path.Observe(batch, 331, {reads, writes, 320, 180, 1, {8, 8, 1}, false, &active, pixel});
    path.Submit(batch);
    path.Finish(taa::Identity(next.resource));
    return offer;
  };
  run(0, true, targets);
  run(1, true, targets);
  auto offer = run(2, true, targets);
  Check(offer && !offer->replaceable && offer->depth.resource == depth.resource
            && offer->color.resource == color.resource && offer->motion.resource == motion.resource
            && offer->motion_encoding.CurrentJitter() && offer->output.resource == resources.Id(9),
        "actual PS roles must beat more recent and higher-ranked textures without replacing the draw");
  std::array<float, 64> values{};
  values[20] = std::bit_cast<float>(5u);
  values[21] = std::bit_cast<float>(11u);
  values[24] = 1280;
  values[25] = 720;
  values[42] = .5f / 1280;
  values[43] = -1.f / 720;
  values[48] = values[53] = values[58] = values[63] = 1;
  taa::Sampling sampling;
  unsigned reads = 0;
  const auto capture = [&](uint32_t counter) {
    values[5] = std::bit_cast<float>(counter);
    sampling.Observe(*offer, 4, [&](size_t i, std::span<float> block) {
      ++reads;
      Check(i == 2, "confirmed layout enumerated an unrelated CBV");
      std::ranges::copy(values, block.begin());
      return values.size();
    }, false, &targets);
  };
  capture(6);
  Check(reads == 1 && offer->phase && offer->jitter_x == -.25f && offer->jitter_y == -.5f
            && offer->region.width == 1280 && offer->region.height == 720
            && offer->region.x == 5 && offer->region.y == 11 && offer->clip_to_previous
            && (*offer->clip_to_previous)[0] == 1 && offer->counter == 6 && !offer->reset,
        "single upload must supply the actual origin, signed pixel phase and camera");
  offer = run(3, true, targets);
  Check(offer.has_value(), "lost PS feedback");
  values[24] = 960;
  values[42] = 0;
  capture(8);
  Check(reads == 2 && offer->reset && offer->jitter_x == 0 && offer->region.width == 960,
        "discontinuous counter and dynamic viewport must be read on this draw");
  const std::array bound{motion, color, resources.history, depth};
  const std::array outputs{resources.accumulated, resources.output};
  const Pass pass{.reads = bound, .writes = outputs, .targets = &targets, .pixel = true};
  const auto bridge = taa::SourceInputs(pass, [&](uint32_t) { return std::span(values); });
  Check(bridge && bridge->temporal && bridge->phase && bridge->numbers.frame_index == 8 && bridge->x == 5
        && bridge->motion_encoding.CurrentJitter() && bridge->output.resource == resources.output.resource,
        "Bridge shader roles and CPU phase");
  const auto short_read = taa::SourceInputs(pass, [&](uint32_t) { return std::span(values).first(24); });
  Check(short_read && !short_read->phase && short_read->depth.resource == depth.resource
            && short_read->numbers.renderWidth == color.width && short_read->numbers.frame_index == 8,
        "short constant buffer fabricated phase or dropped independent guides");
  auto missing = targets;
  missing.motion = UINT32_MAX;
  const auto depth_only = taa::SourceInputs({.reads = bound, .writes = outputs, .targets = &missing, .pixel = true},
      [](uint32_t) { return std::span<const float>{}; });
  Check(depth_only && depth_only->depth.resource && !depth_only->motion.resource && !depth_only->phase,
        "missing M and jitter cannot suppress a real D");
  auto secondary = std::make_shared<db::program::Bindings>();
  secondary->pass = "tsr-dilate";
  secondary->Get(Field::DEPTH) = program.Get(Field::DEPTH);
  secondary->Get(Field::MOTION) = program.Get(Field::MOTION);
  shader12::Targets standalone{.program = secondary, .depth = 3, .motion = 0};
  const Pass dilation{.reads = bound, .writes = {&resources.dilated, 1}, .targets = &standalone};
  const auto directed = taa::SourceInputs(dilation, [](uint32_t) { return std::span<const float>{}; });
  Check(directed && directed->guides_only && !directed->color.resource && directed->motion.resource == motion.resource
            && directed->depth.resource == depth.resource && directed->output.resource == resources.dilated.resource,
        "dilation may identify the guides before any temporal color or feedback");
  taa::DisplayPath scene;
  scene.Begin(4);
  const auto draw = [&](bool linked) {
    taa::Batch batch;
    const auto result = scene.Observe(batch, 778, dilation);
    Check(batch.sizes.empty(), "guide-only dispatch reported a TAA working resolution");
    auto display = taa::Identity(resources.output.resource);
    if (linked) batch.Transfer(display, taa::Identity(resources.dilated.resource));
    else batch.Write(display);
    scene.Submit(batch);
    scene.Finish(display);
    return result;
  };
  Check(!draw(false) && !draw(true), "unrelated display proved a depth candidate");
  const auto observed = draw(true);
  Check(observed && observed->guides_only && !observed->replaceable && !observed->color.resource
            && observed->motion.resource == motion.resource && observed->depth.resource == depth.resource,
        "an actual scene pass may supply D and M without TAA, jitter, history or SDK success");
  fsr::Receipt submitted;
  const auto combined = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  submitted.Apply({.kind = fsr::Operation::TRANSITION, .resource = depth.resource, .state = combined});
  submitted.Apply({.kind = fsr::Operation::READ, .resource = depth.resource, .state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE});
  submitted.Apply({.kind = fsr::Operation::MATCH, .match = std::make_shared<fsr::Match>(*bridge)});
  auto* screen = resources.Id(11);
  auto* post = resources.Id(10);
  submitted.Apply({.kind = fsr::Operation::POST, .resource = post, .source = resources.output.resource});
  submitted.Apply({.kind = fsr::Operation::COPY, .resource = screen, .source = post});
  Check(submitted.Reaches(screen) && submitted.match.depth.state == combined, "PS postprocess or combined depth state lost");
  submitted.Apply({.resource = screen});
  Check(!submitted.Reaches(screen) && submitted.Reaches(post), "replacement retained a stale display branch");
  submitted = {};
  submitted.Apply({.kind = fsr::Operation::READ, .resource = motion.resource, .state = Recording::READ});
  submitted.Apply({.kind = fsr::Operation::READ, .resource = depth.resource, .state = Recording::READ});
  submitted.Apply({.kind = fsr::Operation::MATCH, .match = std::make_shared<fsr::Match>(*directed)});
  submitted.Apply({.kind = fsr::Operation::BEGIN_POST});
  submitted.Apply({.kind = fsr::Operation::READ, .resource = resources.dilated.resource,
                   .source = resources.dilated.resource, .state = Recording::READ});
  submitted.Apply({.kind = fsr::Operation::POST, .resource = resources.history.resource});
  submitted.Apply({.kind = fsr::Operation::POST, .resource = post});
  submitted.Apply({.kind = fsr::Operation::BEGIN_POST});
  submitted.Apply({.kind = fsr::Operation::POST, .resource = screen});
  Check(submitted.Reaches(post) && !submitted.Reaches(screen), "a TSR dependency escaped into a later pass");
  submitted.Apply({.kind = fsr::Operation::READ, .resource = post, .source = post, .state = Recording::READ});
  submitted.Apply({.kind = fsr::Operation::POST, .resource = screen});
  auto final = *directed;
  final.guides_only = false;
  final.output.resource = screen;
  final.motion = {};
  submitted.Apply({.kind = fsr::Operation::MATCH, .match = std::make_shared<fsr::Match>(final)});
  Check(submitted.Reaches(screen) && submitted.match.motion.resource == motion.resource,
        "a linked later resolve did not keep the independently established M");
  submitted.Apply({.kind = fsr::Operation::MATCH, .match = std::make_shared<fsr::Match>(*directed)});
  Check(submitted.Reaches(screen), "a later auxiliary pass displaced an actual resolve");
  db::program::Publish(nullptr);
  Check(!db::program::Read(tag), "retired program retained");
}

// Adapted from MFG Unlocker JitterRows and TestGameJitter. Completion
// occurs several frames after recording, including more than one period.
void CheckDeferredPhase() {
  namespace taa = renodx::addons::dlss5::scene_feed::taa_dx12;
  taa::Sampling history;
  taa::Offer sample{.region = {1920, 1080}, .generation = 4, .shape = 15, .pipeline = 27};
  sample.unreadable[1] = {0x1000, 256};
  const auto jitter = [](uint64_t frame, uint32_t base) {
    return (fsr::policy::Halton(static_cast<uint32_t>((frame + 2) % 8 + 1), base) - .5f) * .75f;
  };
  const auto record = [&](bool changed = false) {
    history.Observe(sample, 2, [&](size_t index, std::span<float> values) {
      if (!index) return 0u;
      std::fill_n(values.begin(), 64, 0.f);
      values[0] = static_cast<float>(sample.frame);
      values[12] = changed ? .22f : jitter(sample.frame, 2) / 1920.f;
      values[13] = jitter(sample.frame, 3) / 1080.f;
      return 64u;
    }, true);
  };
  for (sample.frame = 1; sample.frame <= 160; ++sample.frame) record();
  auto current = sample;
  current.frame = 170;
  const auto offset = history.Predict(current);
  Check(offset && std::abs(offset->x - jitter(current.frame, 2)) < 1.e-6f
            && std::abs(offset->y - jitter(current.frame, 3)) < 1.e-6f,
        "late constants applied to their readback frame instead of the current phase");
  ++current.generation;
  Check(!history.Predict(current), "crossed a Scene Feed cycle with stale phase");
  --current.generation;
  sample.frame = current.frame;
  record();
  ++current.frame;
  const auto resumed = history.Predict(current);
  Check(resumed && std::abs(resumed->x - jitter(current.frame, 2)) < 1.e-6f
            && std::abs(resumed->y - jitter(current.frame, 3)) < 1.e-6f,
        "lost the calibrated phase after a gap in completed samples");
  sample.frame = current.frame++;
  record(true);
  Check(!history.Predict(current), "a changed periodic signal kept its prediction");
}

void CheckDirectedConstants() {
  namespace db = renodx::addons::dlss5::scene_feed::database;
  namespace taa = renodx::addons::dlss5::scene_feed::taa_dx12;
  static std::array<db::Recipe, 12> recipes;
  static std::array<uint64_t, 12> layouts{};
  static unsigned lookups = 0, contradictions = 0, proofs = 0;
  static auto state = db::State::UNKNOWN;
  db::exchange = +[](uint32_t, const db::Key* key, db::Evidence event, const db::Recipe* recipe,
                     db::Reading* out) noexcept {
    const auto i = static_cast<size_t>(key->field);
    if (event == db::Evidence::LOOKUP) {
      ++lookups;
      if (layouts[i] == key->layout && key->api == db::Api::DX12) {
        out->recipe = recipes[i];
        out->state = state;
      }
    } else if (event == db::Evidence::CONTRADICTION) {
      ++contradictions;
    } else {
      if (event == db::Evidence::PROVEN) ++proofs;
      layouts[i] = key->layout;
      recipes[i] = *recipe;
    }
  };
  const auto fsr_read = [](fsr::ConstantSites& sites, size_t valid, bool sdk = false) {
    uint32_t reads = 0;
    sites.Read(42, 4, [](size_t i) { return i + 7; }, [&](size_t i, auto locate) {
      ++reads;
      if (auto* location = locate(sdk)) location->standard = sdk && i == valid;
      return i == valid;
    });
    return reads;
  };
  fsr::ConstantSites initial;
  Check(fsr_read(initial, 3) == 4, "new FSR layout searches current uploads");
  Check(!proofs && fsr_read(initial, 3, true) == 1 && fsr_read(initial, 3, true) == 1 && proofs == 1,
        "FSR2 promotes the location once only after an SDK-layout match");
  state = db::State::LEARNING;
  fsr::ConstantSites learning;
  Check(fsr_read(learning, 3) == 1 && fsr_read(learning, 1) == 3, "FSR tries the learned upload first, then recovers");
  fsr::ConstantSites single;
  const auto before = lookups;
  const auto source = [](size_t) { return 5u; };
  single.Read(43, 1, source, [](size_t, auto locate) {
    Check(!locate(true), "the SDK layout needs no hint");
    return true;
  });
  Check(lookups == before, "a single SDK buffer needs no extra lookup");
  const auto custom = [&](uint64_t shader, uint32_t jitter, bool known) {
    single.Read(shader, 1, source, [&](size_t, auto locate) {
      auto* location = locate(false);
      Check(location && location->scale == (known ? 12u : 0u) && (!known || location->jitter == jitter),
            "alternating shaders retain their own single-buffer locations");
      *location = {.jitter = jitter, .scale = 12};
      return true;
    });
  };
  custom(44, 5, false);
  custom(45, 3, false);
  custom(44, 5, true);
  custom(45, 3, true);
  const auto& custom_site = recipes[static_cast<size_t>(db::Field::SR)];
  Check(lookups == before + 2 && custom_site.count == 3 && custom_site.words[1] == 3 && custom_site.words[2] == 12,
        "custom offsets share the existing source rule");
  state = db::State::CONFIRMED;
  fsr::ConstantSites cold_sites;
  cold_sites.Read(45, 1, source, [](size_t, auto locate) {
    const auto* current = locate(false);
    Check(current && current->jitter == 3 && current->scale == 12, "cold confirmed layout skips first-frame discovery");
    return true;
  });
  {
    const auto initial_lookups = lookups;
    auto program = std::make_shared<db::program::Bindings>();
    program->pass = "fsr2-rcas";
    program->Get(Field::DIMENSIONS) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
                                       .value = "uint2", .words = {0, 0}, .count = 2};
    shader12::Targets cbv{.program = program};
    cbv.Constant(0, UINT32_MAX, 3);
    fsr::ConstantSites sites;
    const auto sample = [&](size_t valid) {
      std::array<unsigned, 4> calls{};
      sites.Read(71, calls.size(), source, [&](size_t i, auto locate) {
        Check(++calls[i] == 1, "an upload was mapped twice for one dispatch");
        if (i != valid) return false;
        if (auto* current = locate(true)) current->standard = true;
        return true;
      }, cbv.fsr);
      return calls;
    };
    Check(sample(3) == std::array{0u, 0u, 0u, 1u} && lookups == initial_lookups,
          "a confirmed SDK header must avoid enumeration and generic lookups");
    Check(sample(2) == std::array{1u, 1u, 1u, 1u} && sample(2) == std::array{0u, 0u, 1u, 1u},
          "an unreadable preferred buffer failed to resume and remember discovery");
    Check(sample(3) == std::array{0u, 0u, 0u, 1u}, "the original SDK header did not recover");
  }
  {
    const auto initial_lookups = lookups;
    auto program = std::make_shared<db::program::Bindings>();
    program->pass = "scene";
    shader12::Targets slots{.program = program};
    taa::Sampling guides;
    unsigned samples = 0;
    const auto read = [&](uint64_t frame) {
      taa::Offer guide{.region = {1920, 1080}, .frame = frame, .generation = 8, .shape = 16,
                       .pipeline = 31, .shader_layout = 92, .guides_only = true};
      guides.Observe(guide, 4, [&](size_t i, std::span<float> values) {
        ++samples;
        Check(i == 2, "a guide mapped an unrelated constant buffer");
        values[0] = std::bit_cast<float>(static_cast<uint32_t>(frame));
        return 1u;
      }, false, &slots);
      return guide;
    };
    Check(!read(1).phase && samples == 0 && lookups == initial_lookups,
          "a depth-only shader initiated temporal discovery");
    program->Get(Field::RESET) = {.state = db::State::CONFIRMED, .slot = 1, .method = "shader.cbv",
                                  .value = "counter", .words = {1, 0}, .count = 2};
    slots.Constant(1, UINT32_MAX, 2);
    Check(read(2).counter == 2u && read(3).counter == 3u && samples == 2 && lookups == initial_lookups,
          "an isolated guide counter needs only its current upload");
  }
  const auto sample = [](taa::Sampling& history, uint32_t width, uint64_t layout, uint64_t frame) {
    unsigned reads = 0;
    taa::Offer image{.color = {.width = 1920, .height = 1080, .format = Recording::PICTURE},
                     .region = {1920, 1080}, .frame = frame, .generation = 8, .shape = 16,
                     .pipeline = 31, .shader_layout = layout};
    history.Observe(image, 4, [&](size_t i, std::span<float> values) {
      ++reads;
      if (i != 0 && i != 2) return 0u;
      std::fill_n(values.begin(), 48, 0.f);
      const auto size = [&](uint32_t at, float w, float h) {
        values[at] = w;
        values[at + 1] = h;
        values[at + 2] = 1.f / w;
        values[at + 3] = 1.f / h;
      };
      size(8, 1920, 1080);
      if (i == 0) {
        // An auxiliary view describes the entire texture. Discovery
        // must keep the later scene subrectangle as the learned source.
        size(4, 1920, 1080);
        return 12u;
      }
      size(4, static_cast<float>(width), 720);
      for (auto at : {16, 32}) {
        values[at] = values[at + 5] = values[at + 11] = 1.f;
        values[at + 14] = .01f;
      }
      values[24] = .5f / width;
      return 48u;
    });
    Check(image.phase && std::abs(image.jitter_x - .25f) < 1e-5f && image.region.width == width
              && image.region.height == 720, "same-frame UE view and live subrectangle");
    return reads;
  };
  state = db::State::UNKNOWN;
  taa::Sampling learn;
  Check(sample(learn, 1280, 5, 1) > 1, "unknown layout keeps discovery");
  state = db::State::CONFIRMED;
  taa::Sampling reuse;
  Check(sample(reuse, 1120, 5, 1) == 1, "shared viewport and jitter read a single live binding");
  const auto cold = lookups;
  Check(sample(reuse, 1088, 5, 2) == 1 && lookups == cold, "dynamic rendering keeps the same layout");
  Check(sample(reuse, 1096, 6, 3) > 1, "new shader layout resumes automatic discovery");
  Check(contradictions == 0, "a changed binding or layout alone is not a contradiction");

  taa::Offer gpu{.region = {1920, 1080}, .frame = 1, .generation = 8, .shape = 16,
                 .pipeline = 31, .shader_layout = 7};
  gpu.unreadable[1] = {0x1000, 256};
  const auto jitter = static_cast<size_t>(db::Field::JITTER);
  layouts[jitter] = db::Layout({gpu.shader_layout, gpu.unreadable.size(), true});
  recipes[jitter] = {.words = {1, 12, 8}, .count = 3};
  recipes[jitter].Set("uv");
  taa::Sampling late;
  Check(late.DeferredSource(gpu) == 1 && !late.Predict(gpu), "known source still needs real samples");
  const auto read = [&](size_t i, std::span<float> row) {
    if (i != 1) return 0u;
    std::fill_n(row.begin(), 64, 0.f);
    row[12] = .25f / 1920.f;
    row[13] = -.125f / 1080.f;
    return 64u;
  };
  late.Observe(gpu, gpu.unreadable.size(), read, true);
  ++gpu.frame;
  Check(!late.Predict(gpu), "missing phase cannot use the latest readback");
  gpu.frame = 9;
  const auto phase = late.Predict(gpu);
  Check(phase && std::abs(phase->x - .25f) < 1e-5f && std::abs(phase->y + .125f) < 1e-5f,
        "confirmed GPU phase reads the matching application frame");
  ++gpu.shader_layout;
  Check(!late.Predict(gpu), "a different root layout must not inherit the old phase");
  --gpu.shader_layout;
  gpu.unreadable[1].bytes = 0;
  Check(!late.DeferredSource(gpu) && !late.Predict(gpu) && !contradictions, "missing source keeps discovery");
  db::exchange = nullptr;
}

void CheckSubmittedAlias() {
  Recording fixture;
  fsr::Receipt receipt;
  const fsr::Match match{.color = fixture.color, .depth = fixture.depth, .motion = fixture.vectors,
                         .accumulated = fixture.accumulated, .output = fixture.output};
  const auto match_current = [&] {
    receipt.Apply({.kind = fsr::Operation::READ, .resource = fixture.vectors.resource, .state = Recording::READ});
    receipt.Apply({.kind = fsr::Operation::READ, .resource = fixture.depth.resource, .state = Recording::READ});
    receipt.Apply({.kind = fsr::Operation::MATCH, .match = std::make_shared<fsr::Match>(match)});
  };
  const auto placement = [&](ID3D12Resource* resource) -> ::scene_feed::order::Placement {
    if (resource == fixture.vectors.resource) return {fixture.Id(9), 0, 65536};
    if (resource == fixture.depth.resource) return {fixture.Id(9), 65536, 65536};
    if (resource == fixture.Id(10)) return {fixture.Id(9), 32768, 32768};
    if (resource == fixture.Id(11)) return {fixture.Id(9), 131072, 65536};
    return {};
  };
  match_current();
  receipt.Alias(nullptr, nullptr, placement);
  receipt.Alias(nullptr, fixture.Id(11), placement);
  Check(receipt.match.motion.resource && receipt.match.depth.resource && receipt.picture,
        "dual-wildcard and adjacent allocation preserve field and picture receipts");
  receipt.Alias(nullptr, fixture.Id(10), placement);
  Check(!receipt.match.motion.resource && receipt.match.depth.resource && receipt.picture,
        "wildcard before with overlapping after invalidates only the taken motion allocation");
  match_current();
  receipt.Alias(fixture.depth.resource, nullptr, placement);
  Check(receipt.match.motion.resource && !receipt.match.depth.resource && receipt.picture,
        "named outgoing resource invalidates even when incoming placement is unknown");
}

void CheckSubmittedReceipt() {
  Recording fixture;
  const auto display = fixture.Id(10);
  const auto other = fixture.Id(11);
  fsr::Receipt receipt;
  const fsr::Match match{.color = fixture.color, .depth = fixture.depth, .motion = fixture.vectors,
                         .accumulated = fixture.accumulated, .output = fixture.output};
  receipt.Apply({.kind = fsr::Operation::TRANSITION, .resource = fixture.depth.resource,
                 .state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE});
  receipt.Apply({.kind = fsr::Operation::READ, .resource = fixture.vectors.resource,
                 .state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE});
  receipt.Apply({.kind = fsr::Operation::MATCH, .match = std::make_shared<fsr::Match>(match)});
  Check(receipt.picture != display, "RCAS recorded output is not yet the displayed image");
  Check(receipt.depth_state_known && receipt.motion_state_known
            && receipt.match.motion.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        "actual compute SRV read establishes the field state without a transition");
  receipt.Apply({.kind = fsr::Operation::COPY, .resource = display, .source = fixture.output.resource});
  receipt.Apply({.kind = fsr::Operation::TRANSITION, .resource = fixture.vectors.resource,
                 .state = D3D12_RESOURCE_STATE_RENDER_TARGET});
  Check(receipt.picture == display && receipt.motion_state_known
            && receipt.match.motion.state == D3D12_RESOURCE_STATE_RENDER_TARGET,
        "submitted copy and final source state");
  receipt.Apply({.kind = fsr::Operation::UNKNOWN_STATE, .resource = fixture.depth.resource});
  Check(!receipt.depth_state_known && receipt.match.depth.resource, "unknown enhanced layout is not a content overwrite");
  receipt.Apply({.kind = fsr::Operation::TRANSITION, .resource = fixture.depth.resource,
                 .state = D3D12_RESOURCE_STATE_DEPTH_WRITE});
  Check(receipt.depth_state_known && receipt.match.depth.state == D3D12_RESOURCE_STATE_DEPTH_WRITE,
        "later actual layout recovers the same field");
  const auto combined = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  receipt.Apply({.kind = fsr::Operation::TRANSITION, .resource = fixture.depth.resource, .state = combined});
  receipt.Apply({.kind = fsr::Operation::READ, .resource = fixture.depth.resource,
                 .state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE});
  Check(receipt.match.depth.state == combined, "actual read preserves a compatible explicit combined state");
  receipt.Apply({.kind = fsr::Operation::DRAW, .resource = display});
  Check(receipt.picture == display, "overlay does not discard established base picture lineage");
  receipt.Apply({.resource = fixture.vectors.resource});
  Check(!receipt.match.motion.resource && receipt.match.depth.resource, "post-FSR overwrite only drops the affected plane");
  receipt.Apply({.kind = fsr::Operation::COPY, .resource = display, .source = other});
  Check(!receipt.picture, "replacement by unrelated output invalidates association");
  fsr::SubmittedClock clock;
  fsr::Constants values;
  values.frame_index = 5;
  Check(!clock.Advance(values, 100), "first observation is not a game reset");
  values.frame_index = 6;
  Check(!clock.Advance(values, 101), "consecutive FSR frames");
  values.frame_index = 10;
  Check(!clock.Advance(values, 105), "an observation gap is not a reset");
  values.frame_index = 0;
  Check(clock.Advance(values, 106), "explicit FSR counter reset");
  values.frame_index = 3;
  Check(clock.Advance(values, 107), "continuous app sequence with FSR time discontinuity");
}
}  // namespace

int main() try {
  CheckRecognition();
  CheckTemporalPath();
  CheckLearningInputs();
  CheckProgramBindings();
  CheckUavRelations();
  renodx::addons::dlss5::scene_feed::taa_dx12::camera_test::CheckProgramCamera();
  CheckDeferredPhase();
  CheckDirectedConstants();
  CheckSubmittedReceipt();
  CheckSubmittedAlias();
  std::puts("NR_RELEASE_PARITY scene-fsr2-dx12 recognition layouts=20,21,custom viewport=dynamic history=1 overwrite=1 recovery=1");
#if defined(NR_NEXUS_DEV_CONTROL)
  std::puts("PASS scene-fsr2-dx12 dev=1");
#else
  std::puts("PASS scene-fsr2-dx12 dev=0");
#endif
  return 0;
} catch (const std::exception& error) {
  std::fprintf(stderr, "FAIL scene-fsr2-dx12 CPU: %s\n", error.what());
  return 1;
}
