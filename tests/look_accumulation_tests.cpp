/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <d3d12sdklayers.h>
#include <d3dcompiler.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

#include "d3d12_test_gpu.hpp"
#include "look_accumulation.hpp"
#include "look_accumulation_motion.hpp"
#include "look_accumulation_timeline.hpp"

#if !defined(NR_NEXUS_TEST_WARP_ONLY)
#error The accumulation pixel fixture must use WARP.
#endif

int wmain(int argc, wchar_t** argv) {
  using d3d12_test::Check;
  using d3d12_test::ComPtr;
  using d3d12_test::Gpu;
  namespace look = renodx::addons::dlss5::look;
  try {
    Check(argc == 2, "supply fixture shader absolute path");
    Check(look::kAccumulationHistoryBytes == 12 && look::kAccumulationMaskedHistoryBytes == 16, "history stride");
    Check(std::abs(look::AccumulationWeight(.08f, 80.f) - std::exp(-1.f)) < 1e-7f, "EMA time constant");
    Check(std::abs(std::pow(look::AccumulationWeight(.02f, 80.f), 4.f)
                  - look::AccumulationWeight(.08f, 80.f)) < 1e-6f, "real observation time across frame rates");
    Check(look::AccumulationWeight(.251f, 80.f) == 0.f
          && look::AccumulationWeight(0.f, 80.f) == 0.f
          && look::AccumulationWeight(std::numeric_limits<float>::quiet_NaN(), 80.f) == 0.f, "invalid time breaks continuity");
    Check(look::AccumulationWeight(.08f, 1.f) == look::AccumulationWeight(.08f, 10.f)
          && look::AccumulationWeight(.08f, 500.f) == look::AccumulationWeight(.08f, 250.f), "supported time range");

    namespace guides = renodx::addons::dlss5::temporal_guides;
    const auto frame = [](uint64_t sequence, int64_t ns, uint64_t output_epoch = 6u) {
      return guides::Frame{
          .output = {.swapchain = 1, .device = 2, .generation = output_epoch},
          .source = {.source = 3, .generation = 4, .sequence = sequence, .output_epoch = output_epoch},
          .time = {.ticks = ns, .clock = 5},
          .region = {.width = 8, .height = 8}};
    };
    const auto layout = look::AccumulationLayout{.edit_definition = 1, .width = 8, .height = 8,
                                                 .mode = look::AccumulationMode::OPTICAL_FLOW_PLUS};
    constexpr auto observe = look::AccumulationOperation::OBSERVE;
    constexpr auto transport = look::AccumulationOperation::TRANSPORT;
    constexpr auto motion = look::AccumulationMotion::NATIVE;
    look::AccumulationTimeline timeline;
    const auto f1 = frame(1, 1'000'000);
    const auto f2 = frame(2, 21'000'000);
    const auto f3 = frame(3, 41'000'000);
    const auto f4 = frame(4, 61'000'000);
    const auto first = timeline.Prepare(layout, {.current = f1}, observe, motion, 80.f);
    Check(first && !first->read_prior && timeline.published == 0, "recording does not publish");
    auto duplicate = f1;
    duplicate.source.roles = 2;
    Check(!timeline.Prepare(layout, {.current = duplicate}, observe, motion, 80.f),
          "different delivery roles for the same source content cannot make a new observation");
    Check(first->write_version == 1u && first->read_version == 0u, "opaque GPU ownership uses exact versions");
    Check(timeline.Resolve(*first, true) && timeline.observation.source.sequence == 1 && timeline.written == 1,
          "first ordered acceptance seeds one observation");
    auto generated = f2;
    generated.content = guides::Content::GENERATED;
    Check(!timeline.Prepare(layout, {.previous = f1, .current = generated, .continuous = true}, observe, motion, 80.f),
          "generated frame cannot advance");
    const auto copy = timeline.Prepare(layout, {.previous = f1, .current = f2, .continuous = true}, transport, motion, 80.f);
    Check(copy && copy->read_prior && copy->write_half == 0 && copy->read_version == first->write_version
          && copy->write_version == first->write_version + 1u, "transport reads the last accepted half and version");
    Check(timeline.Resolve(*copy, true) && timeline.spatial.source.sequence == 2
          && timeline.observation.source.sequence == 1, "transport advances only placement");
    Check(!timeline.Resolve(*copy, true), "recording replay cannot publish twice");
    const auto refresh = timeline.Prepare(layout, {.previous = f2, .current = f3, .continuous = true}, observe, motion, 60.f);
    Check(refresh && refresh->read_prior
          && std::abs(refresh->history_weight - look::AccumulationWeight(.04f, 60.f)) < 1e-6f,
          "elapsed from previous true observation; changed response did not invalidate");
    Check(!timeline.Resolve(*refresh, false) && timeline.published == 0 && timeline.written == 0,
          "failed color acceptance cannot publish a written candidate");
    const auto recovered = timeline.Prepare(layout, {.previous = f3, .current = f4, .continuous = true}, observe, motion, 80.f);
    Check(recovered && !recovered->read_prior, "next source cannot see failed tail contents");
    const auto other = timeline.Prepare(layout, {.current = frame(1, 80'000'000, 7)}, observe, motion, 80.f);
    Check(other && other->epoch != recovered->epoch && !timeline.Resolve(*recovered, true), "late success cannot cross output generation");
    Check(timeline.Resolve(*other, true), "new output publishes only its own acceptance");
    const auto no_motion = timeline.Prepare(layout, {.current = frame(2, 100'000'000, 7)}, observe,
                                            look::AccumulationMotion::NONE, 80.f);
    Check(!no_motion && timeline.observation.source.sequence == 1, "missing motion isn't an observation");
    const auto gap = timeline.Prepare(layout, {.previous = frame(2, 100'000'000, 7), .current = frame(3, 120'000'000, 7),
                                                .continuous = true}, observe, motion, 80.f);
    Check(gap && !gap->read_prior, "exact previous placement required after missing motion");


    constexpr auto jittered = look::MotionRaster::JITTERED;
    constexpr auto unjittered = look::MotionRaster::UNJITTERED;
    look::AccumulationMotionInput borrowed{.origin = look::AccumulationMotion::NATIVE,
        .sample_raster = jittered, .displacement_raster = unjittered, .color_raster = unjittered,
        .sampled_region = {16, 20, 640, 360}, .visible_source = {8, 12, 1920, 1080},
        .texture_size = {768, 420}, .full_source_size = {2048, 1200}, .work_size = {960, 540},
        .velocity_scale = {1.f, -1.f}, .current_jitter = std::array{.001f, -.002f},
        .previous_jitter = std::array{-.0005f, .001f}};
    const auto post = look::MapAccumulationMotion(borrowed);
    Check(post && post->base == std::array<uint32_t, 2>{16, 20}
          && post->grid == std::array<uint32_t, 2>{640, 360}
          && post->scale == std::array{1.5f, -1.5f}
          && std::abs(post->sample_bias[0] - .64f) < .0001f
          && post->displacement_bias == std::array{0.f, 0.f}, "native signed scale and post-SR subrect sampling");
    borrowed.color_raster = jittered;
    const auto pre = look::MapAccumulationMotion(borrowed);
    Check(pre && pre->sample_bias == std::array{0.f, 0.f}
          && std::abs(pre->displacement_bias[0] + 1.44f) < .0001f
          && std::abs(pre->displacement_bias[1] - 1.62f) < .0001f, "pre-SR raster uses the jitter difference only");
    borrowed.previous_jitter.reset();
    Check(!look::MapAccumulationMotion(borrowed), "unknown jitter is not an assumed zero");
    borrowed.color_raster = unjittered;
    borrowed.sample_raster = unjittered;
    borrowed.units = look::MotionDisplacement::FULL_SOURCE_UV;
    borrowed.origin = look::AccumulationMotion::NVIDIA;
    const auto estimated = look::MapAccumulationMotion(borrowed);
    Check(estimated && estimated->scale == std::array{1024.f, -600.f}, "dense UV displacement maps through source rectangle");
    borrowed.sampled_region.x = 500;
    Check(!look::MapAccumulationMotion(borrowed), "unreadable motion subrect is rejected");
    Check(look::AccumulationHistoryHalfBytes(35, 18, false) == (35u * 18u * 12u + 24u)
          && look::AccumulationHistoryHalfBytes(35, 18, true) == (35u * 18u * 16u + 24u)
          && look::AccumulationHistoryHalfBytes(16384, 16384, true) == 0, "bounded byte stride including per-tile owner tags");

    ComPtr<ID3D12Debug> debug;
    Check(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))), "mandatory D3D12 debug layer");
    debug->EnableDebugLayer();
    Gpu gpu;
    ComPtr<ID3D12InfoQueue> validation;
    Check(SUCCEEDED(gpu.device.As(&validation)), "mandatory D3D12 info queue");
    const D3D12_ROOT_PARAMETER parameter{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV,
                                         .Descriptor = {.ShaderRegister = 0}};
    const D3D12_ROOT_SIGNATURE_DESC root_desc{.NumParameters = 1, .pParameters = &parameter};
    ComPtr<ID3DBlob> root_bytes;
    ComPtr<ID3DBlob> diagnostics;
    Check(SUCCEEDED(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &root_bytes, &diagnostics)),
          "serialize raw result UAV root signature");
    ComPtr<ID3D12RootSignature> root;
    Check(SUCCEEDED(gpu.device->CreateRootSignature(0, root_bytes->GetBufferPointer(), root_bytes->GetBufferSize(),
                                                   IID_PPV_ARGS(&root))), "root signature");
    ComPtr<ID3DBlob> cs;
    const auto compiled = D3DCompileFromFile(argv[1], nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main",
                                             "cs_5_1", D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &cs,
                                             diagnostics.ReleaseAndGetAddressOf());
    if (diagnostics != nullptr) {
      std::cerr << static_cast<const char*>(diagnostics->GetBufferPointer()) << '\n';
    }
    Check(SUCCEEDED(compiled), "compile shared math through FXC");
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipe_desc{.pRootSignature = root.Get(),
        .CS = {cs->GetBufferPointer(), cs->GetBufferSize()}};
    ComPtr<ID3D12PipelineState> pipeline;
    Check(SUCCEEDED(gpu.device->CreateComputePipelineState(&pipe_desc, IID_PPV_ARGS(&pipeline))), "pipeline");
    constexpr size_t kCaseCount = 16;
    constexpr UINT64 kBytes = 64 * kCaseCount + 4 * 16;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC result_desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = kBytes,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    ComPtr<ID3D12Resource> result;
    Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &result_desc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&result))), "result buffer");
    auto readback = gpu.Buffer(kBytes, D3D12_HEAP_TYPE_READBACK);
    gpu.list->SetPipelineState(pipeline.Get());
    gpu.list->SetComputeRootSignature(root.Get());
    gpu.list->SetComputeRootUnorderedAccessView(0, result->GetGPUVirtualAddress());
    gpu.list->Dispatch(1, 1, 1);
    gpu.Transition(result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.Retain(readback.Get());
    gpu.list->CopyBufferRegion(readback.Get(), 0, result.Get(), 0, kBytes);
    gpu.Submit();
    const D3D12_RANGE range{0, kBytes};
    void* output = nullptr;
    Check(SUCCEEDED(readback->Map(0, &range, &output)), "map readback");
    const auto* mapped = static_cast<const uint32_t*>(output);
    const auto at = [&](size_t case_id, size_t member) {
      return std::bit_cast<float>(mapped[case_id * 16 + member]);
    };
    const auto equal = [](float value, float expected, float tolerance, const char* name) {
      if (std::abs(value - expected) > tolerance || !std::isfinite(value)) {
        std::cerr << name << " actual " << value << " expected " << expected << '\n';
        throw std::runtime_error(name);
      }
    };
    constexpr float tol = 0.00001f;
    equal(at(0, 0), 0.0102f, tol, "ordinary signed EMA");
    equal(at(0, 1), -0.0068f, tol, "ordinary negative amplitude");
    equal(at(1, 0), 0.006f, tol, "ordinary seed");
    equal(at(2, 0) * at(2, 3), 0.0054f, tol, "plus seed displayed amplitude");
    equal(at(3, 0), 0.f, tol, "SDR exact zero clears edit");
    equal(at(3, 3), 0.f, tol, "SDR exact zero clears support");
    equal(at(4, 0), 0.012f, tol, "HDR zero retains bounded magnitude");
    equal(at(4, 3), 0.60f * std::pow(.70f, 4.f / 9.f), tol, "plus releases weak observations");
    equal(at(5, 0), -0.006f, tol, "plus flips amplitude on reversal");
    equal(at(5, 3), 0.30f * (1.f - std::pow(.70f, 4.f / 3.f)), tol, "reversal rebuilds support");
    equal(at(6, 0), 0.006f, tol, "poor source match completely rejects prior");
    equal(at(7, 0), 0.f, tol, "hard bypass clears history");
    equal(at(8, 3), 0.90f + (0.60f - 0.90f) * std::pow(.70f, 4.f / 3.f), tol, "rising support builds faster");
    equal(at(9, 0), -0.006f, tol, "near-empty support selects current before reversal branch");
    equal(at(10, 0), 0.006f * .30f - 0.002f * .70f, tol, "ordinary shares common clip");
    equal(at(11, 0), -0.006f, tol, "reversal sign is evaluated using unclipped history");
    equal(at(13, 0), 0.f, tol, "HDR zero without history seeds zero");
    for (size_t i = 0; i < kCaseCount; ++i) {
      for (size_t c = 0; c < 4; ++c) {
        const float exact = at(i, c);
        int exponent = 0;
        (void)std::frexp(std::abs(exact), &exponent);
        const float half_ulp = (exact == 0.f ? 0.f : std::ldexp(1.f, std::max(exponent - 11, -24)));
        equal(at(i, c + 4), exact, half_ulp, "FP16 packed edit roundtrip within one ULP");
      }
      equal(at(i, 12), 0.75f, tol, "transport clips negative per tap");
      equal(at(i, 13), 0.25f, tol, "transport positive tap retained");
      equal(at(i, 14), 2.375f, tol, "transport high tap retained");
      Check(mapped[i * 16 + 15] == 0xff804000u, "RGBA8 normalized ordered mask");
      constexpr uint32_t kValidityMask = 0xc0000000u;
      Check((mapped[i * 16 + 11] & kValidityMask) == (i == 14 ? 0u : (i == 15 ? 0x40000000u : kValidityMask)),
            "independent RGB10 guide/edit valid bits");
      if (i != 14) {
        equal(at(i, 8), 0.20f, .0011f, "signed HDR guide mean X");
        equal(at(i, 9), -1.f / 3.f, .0011f, "negative HDR guide mean preserved");
        equal(at(i, 10), 2.375f / 3.375f, .0011f, "unclipped HDR guide highlight");
      }
    }
    const auto hdr = [&](size_t sample, size_t channel) {
      return std::bit_cast<float>(mapped[kCaseCount * 16 + sample * 4 + channel]);
    };
    std::cout << "HDR chroma +/-0.0001 nit: R=" << hdr(0, 0) << "/" << hdr(1, 0)
              << "; 12 nit to signed RGB: R=" << hdr(2, 0) << "/" << hdr(3, 0) << '\n';
    Check(hdr(0, 3) < 0.f && hdr(1, 3) > 0.f, "near-isoluminant color edits straddle zero luminance change");
    Check(hdr(0, 0) > .5f && hdr(1, 0) > .5f, "the shadow accepts a chroma edit in both luminance directions");
    constexpr std::array signed_target{-2.f, -.5f, 1.f};
    for (size_t c = 0; c < signed_target.size(); ++c) {
      equal(hdr(0, c), hdr(1, c), .001f, "crossing zero luminance change keeps the shadow color continuous");
      equal(hdr(2, c), signed_target[c], tol, "direct midtone edit preserves signed scRGB");
      equal(hdr(3, c), signed_target[c], tol, "transported midtone edit preserves signed scRGB");
    }
    readback->Unmap(0, nullptr);
    for (UINT64 i = 0; i < validation->GetNumStoredMessagesAllowedByRetrievalFilter(); ++i) {
      SIZE_T size = 0;
      validation->GetMessage(i, nullptr, &size);
      std::vector<char> bytes(size);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
      Check(SUCCEEDED(validation->GetMessage(i, message, &size)), "read debug layer");
      if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
        std::cerr << message->pDescription << '\n';
        throw std::runtime_error("unexpected debug layer error");
      }
    }
    std::cout << "PASS NR edit accumulation: CPU motion/publication and 16 WARP shader cases. No NGX or game.\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
