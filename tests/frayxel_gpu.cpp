// SPDX-License-Identifier: MIT
#include "d3d12_test_gpu.hpp"
#include "../third_party/temporal/Frayxel/frayxel_rt_d3d12.h"
#include "../temporal/frayxel_stream.hpp"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <filesystem>
#include <functional>
#include <numeric>
#include <string>
#include <vector>

using namespace d3d12_test;

namespace {
enum class Encoding { SDR, PQ, SCRGB };

struct Runtime {
  HMODULE dll = nullptr;
  FxRtApi12 api{sizeof(FxRtApi12)};
  FxRtRecordPhases12Fn phases = nullptr;
  FxRtRecordViews12Fn views = nullptr;
  FxRtSetNexusHudProtection12Fn hud = nullptr;
  uint32_t version = 0;

  explicit Runtime(const wchar_t* path) {
    dll = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    Check(dll != nullptr, "Frayxel DLL load");
    const auto get = reinterpret_cast<FxRtGetApi12Fn>(GetProcAddress(dll, "fxGetRealtimeApiD3D12"));
    Check(get != nullptr && get(FXRT_ABI_V2, &api) == FXRT_OK, "Frayxel ABI V2");
    phases = reinterpret_cast<FxRtRecordPhases12Fn>(GetProcAddress(dll, "fxRecordPhasesD3D12"));
    views = reinterpret_cast<FxRtRecordViews12Fn>(GetProcAddress(dll, "fxRecordViewsD3D12"));
    hud = reinterpret_cast<FxRtSetNexusHudProtection12Fn>(GetProcAddress(dll, "fxSetNexusHudProtectionD3D12"));
    const auto get_version = reinterpret_cast<FxGetVersionFn>(GetProcAddress(dll, "fxGetVersion"));
    if (get_version) version = get_version();
  }
  ~Runtime() { if (dll) FreeLibrary(dll); }

  void Expect(int result, int expected, const char* name) {
    if (result != expected) {
      std::cerr << name << " expected=" << expected << " actual=" << result << ": " << api.lastError() << '\n';
      throw std::runtime_error(name);
    }
  }
};

DXGI_FORMAT Format(Encoding encoding) {
  switch (encoding) {
    case Encoding::SDR: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case Encoding::PQ: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case Encoding::SCRGB: return DXGI_FORMAT_R16G16B16A16_FLOAT;
  }
  throw std::runtime_error("format");
}

DXGI_FORMAT TypelessFormat(Encoding encoding, bool bgra) {
  if (bgra) return DXGI_FORMAT_B8G8R8A8_TYPELESS;
  switch (encoding) {
    case Encoding::SDR: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case Encoding::PQ: return DXGI_FORMAT_R10G10B10A2_TYPELESS;
    case Encoding::SCRGB: return DXGI_FORMAT_R16G16B16A16_TYPELESS;
  }
  throw std::runtime_error("typeless format");
}

// Bandlimited moving RGB pattern with a reproducible continuous ground truth.
// Texture wraps cyclically so no unrelated newly exposed color edges arise.
std::vector<uint8_t> Pattern(UINT width, UINT height, Encoding encoding, double shift, bool cut = false) {
  std::vector<uint8_t> bytes(size_t(width) * height * (encoding == Encoding::SCRGB ? 8 : 4));
  size_t offset = 0;
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width; ++x) {
      const double u = double(x) - shift;
      const double v = double(y);
      auto wave = .46 + .19 * std::sin(u * .16 + v * .07) + .20 * std::cos(u * .065 - v * .18)
          + .12 * std::sin(u * .39 - v * .26);
      if (cut) wave = .9 - wave * .16;
      const std::array<float, 3> rgb{float(wave), float(.2 + .69 * wave), float(.74 - .5 * wave)};
      if (encoding == Encoding::SCRGB) {
        std::array<uint16_t, 4> p{};
        for (int c = 0; c < 3; ++c) {
          p[c] = DirectX::PackedVector::XMConvertFloatToHalf(rgb[c] * 4.f - .1f);
        }
        p[3] = DirectX::PackedVector::XMConvertFloatToHalf(1.f);
        std::memcpy(bytes.data() + offset, p.data(), 8);
        offset += 8;
      } else if (encoding == Encoding::PQ) {
        uint32_t p = 0xc0000000;
        for (int c = 0; c < 3; ++c) {
          p |= uint32_t(std::lround(rgb[c] * 1023.f)) << (c * 10);
        }
        std::memcpy(bytes.data() + offset, &p, 4);
        offset += 4;
      } else {
        for (int c = 0; c < 3; ++c) {
          bytes[offset++] = uint8_t(std::lround(rgb[c] * 255.f));
        }
        bytes[offset++] = 255;
      }
    }
  }
  return bytes;
}

double Distance(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                UINT width, UINT height, Encoding encoding, bool squared = false) {
  const size_t stride = (encoding == Encoding::SCRGB ? 8 : 4);
  Check(a.size() == b.size() && a.size() == size_t(width) * height * stride, "pixels shape");
  auto channel = [&](const auto& bytes, size_t offset, unsigned c) {
    if (encoding == Encoding::SCRGB) {
      uint16_t p;
      std::memcpy(&p, bytes.data() + offset + c * 2, 2);
      return double(DirectX::PackedVector::XMConvertHalfToFloat(p));
    }
    if (encoding == Encoding::PQ) {
      uint32_t p;
      std::memcpy(&p, bytes.data() + offset, 4);
      return double((p >> (10 * c)) & 1023) / 1023.;
    }
    return double(bytes[offset + c]) / 255.;
  };
  double sum = 0;
  size_t samples = 0;
  // Ignore border-only behavior when checking this continuous motion oracle.
  for (UINT y = 16; y < height - 16; ++y) {
    for (UINT x = 16; x < width - 16; ++x) {
      const size_t offset = (size_t(y) * width + x) * stride;
      for (unsigned c = 0; c < 3; ++c) {
        const double value = channel(a, offset, c);
        Check(std::isfinite(value), "nonfinite output");
        const double delta = value - channel(b, offset, c);
        sum += squared ? delta * delta : std::abs(delta);
        ++samples;
      }
    }
  }
  return sum / double(samples);
}

struct Stream {
  Runtime& runtime;
  Gpu& gpu;
  UINT width, height;
  Encoding encoding;
  FxRtStream12* stream = nullptr;
  ComPtr<ID3D12Resource> input;
  std::array<ComPtr<ID3D12Resource>, FX_MAX_OUTPUTS> outputs;
  TextureTransfer upload;
  std::array<TextureTransfer, FX_MAX_OUTPUTS> readbacks;
  TimestampQueries timer;
  uint64_t previous_id = 0;
  bool typed_views = false, bgra = false;

  Stream(Runtime& rt, Gpu& gpu, UINT w, UINT h, Encoding encoding, unsigned variant, bool readback,
         bool typed_views = false, bool bgra = false)
      : runtime(rt), gpu(gpu), width(w), height(h), encoding(encoding), typed_views(typed_views), bgra(bgra) {
    uint32_t options = FXRT_TIMING;
    if (variant == FXRT_PERFORMANCE) options |= FXRT_HALF_FLOW;
    if (encoding == Encoding::PQ) options |= FXRT_HDR10_PQ;
    if (encoding == Encoding::SCRGB) options |= FXRT_SCRGB;
    const FxRtConfig config{.structSize=sizeof(FxRtConfig), .algorithm=FXRT_FLOW,
        .shaderVariant=variant, .options=options, .lumaMode=FX_LUMA_FLOAT16};
    runtime.Expect(rt.api.create(gpu.queue.Get(), &config, 0, &stream), FXRT_OK, "stream create");
    uint32_t flags = 0;
    runtime.Expect(rt.api.queryFormat(stream, Format(encoding), &flags), FXRT_OK, "query format");
    Check((flags & (FX_FORMAT_INPUT | FX_FORMAT_OUTPUT)) == (FX_FORMAT_INPUT | FX_FORMAT_OUTPUT), "format flags");

    const auto input_format = typed_views ? TypelessFormat(encoding, bgra)
        : bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : Format(encoding);
    input = gpu.Texture(width, height, input_format, D3D12_RESOURCE_STATE_COPY_DEST);
    const D3D12_HEAP_PROPERTIES heap{.Type=D3D12_HEAP_TYPE_DEFAULT};
    auto desc = input->GetDesc();
    desc.Format = Format(encoding);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    for (unsigned i = 0; i < outputs.size(); ++i) {
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&outputs[i]))), "output allocation");
      if (readback) readbacks[i] = gpu.CreateTextureTransfer(outputs[i].Get());
    }
    upload = gpu.CreateTextureTransfer(input.Get());
    timer = CreateTimestampQueries(gpu, 1);
  }
  ~Stream() { if (stream && !gpu.submission_pending) runtime.api.destroy(stream); }

  void Run(uint64_t id, unsigned multiplier, bool reset, bool readback, bool cut = false, bool arbitrary = false,
           const std::vector<uint8_t>* prepared = nullptr, double* nonuniform_reference_error = nullptr,
           const std::vector<float>* replay_targets = nullptr, const std::vector<float>* replay_predictions = nullptr,
           double displacement = 12., double* replay_mse = nullptr, bool probe_hud_staged = false) {
    constexpr std::array<float, 3> nonuniform_times{.15f, .60f, .86f};
    Check(!nonuniform_reference_error || (readback && !cut && (replay_targets || multiplier == 4)), "nonuniform study contract");
    Check(!replay_targets || (replay_targets->size() == multiplier - 1 && nonuniform_reference_error && replay_mse),
          "physical target replay contract");
    Check(!replay_predictions || (replay_predictions->size() == multiplier - 1 && arbitrary && replay_targets),
          "physical prediction replay contract");
    const auto generated = prepared ? std::vector<uint8_t>{} : Pattern(width, height, encoding, double(id) * displacement, cut);
    const auto& current = (prepared ? *prepared : generated);
    auto upload_pixels = bgra ? current : std::vector<uint8_t>{};
    if (bgra) {
      for (size_t p = 0; p < upload_pixels.size(); p += 4) std::swap(upload_pixels[p], upload_pixels[p+2]);
    }
    const auto& source_pixels = bgra ? upload_pixels : current;
    gpu.UploadTexture(input.Get(), upload, source_pixels.data(), source_pixels.size(), upload.row_bytes);
    gpu.Transition(input.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const uint32_t mask = multiplier > 1 ? ((1u << (multiplier - 1)) - 1) : 0;
    const uint32_t slot = uint32_t(id % FXRT_SLOT_COUNT);
    FxRtInput12 in{.structSize=sizeof(FxRtInput12), .flags=reset ? uint32_t(FXRT_RESET_BEFORE) : 0u,
        .multiplier=multiplier, .outputMask=mask, .frameId=id, .timestampNs=id * 16666667ull,
        .slot=slot, .commands=gpu.list.Get(), .current=input.Get()};
    for (unsigned i = 0; i < outputs.size(); ++i) {
      if (mask & (1u << i)) in.outputs[i] = outputs[i].Get();
    }
    FxRtResult result{sizeof(FxRtResult)};
    FxRtPhases phases{};
    timer.Begin(gpu.list.Get(), 0);
    int status = 0;
    if (arbitrary || mask == 0) {
      Check(runtime.phases != nullptr, "phase API");
      in.multiplier = 0;
      in.outputMask = 0;
      phases.count = multiplier - 1;
      for (unsigned i = 0; i < phases.count; ++i) {
        // Shift each requested phase toward the previous real frame.
        phases.times[i] = replay_predictions ? (*replay_predictions)[i]
            : nonuniform_reference_error ? nonuniform_times[i] : (float(i) + .7f) / float(multiplier);
      }
      if (typed_views) {
        Check(runtime.views != nullptr, "typed views API");
        status = runtime.views(stream, &in, bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : Format(encoding), Format(encoding), &phases, &result);
      } else {
        status = runtime.phases(stream, &in, &phases, &result);
      }
    } else {
      if (typed_views) {
        Check(runtime.views != nullptr, "typed views API");
        status = runtime.views(stream, &in, bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : Format(encoding), Format(encoding), nullptr, &result);
      } else {
        status = runtime.api.record(stream, &in, &result);
      }
    }
    timer.EndAndResolve(gpu.list.Get(), 0);
    if (probe_hud_staged) runtime.Expect(runtime.hud(stream, 0), FXRT_NOT_READY, "staged HUD edit rejected");
    const bool warmup = previous_id == 0 || reset;
    runtime.Expect(status, warmup ? FXRT_WARMUP : mask == 0 ? FXRT_HISTORY_ONLY : FXRT_OK, "record");
    Check(result.currentId == id, "current frame identity");
    Check(result.validMask == (warmup ? 0 : mask), "requested/valid mask");
    if (!warmup) Check(result.previousId == previous_id, "prior real-frame identity");
    if (readback && !warmup) {
      for (unsigned i = 0; i < outputs.size(); ++i) {
        if (!(mask & (1u << i))) continue;
        gpu.Transition(outputs[i].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(outputs[i].Get(), readbacks[i]);
        gpu.Transition(outputs[i].Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      }
    }
    gpu.Transition(input.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.Submit();
    runtime.Expect(runtime.api.submitted(stream, slot, gpu.fence.Get(), gpu.serial), FXRT_OK, "commit submission");
    runtime.Expect(runtime.api.retire(stream, slot), FXRT_OK, "retire");
    FxRtTiming timing{sizeof(FxRtTiming)};
    auto timed = runtime.api.pollTiming(stream, &timing);
    if (!warmup && mask) {
      runtime.Expect(timed, FXRT_OK, "timing");
      Check(timing.validMask == mask && timing.currentId == id && timing.previousId == previous_id,
          "timing identity");
    }
    std::cout << "frame=" << id << " prev=" << previous_id << " multiplier=" << multiplier
      << " reset=" << reset << " cut=" << cut << " arbitrary=" << arbitrary << " status=" << status
      << " mask=" << result.validMask << " batch_ms=" << timer.Read(0).gpu_ms
      << " flow_ms=" << timing.flowMs << " fusion_ms=" << timing.fusionMs
      << " sdk_image_bytes=" << runtime.api.imageBytes(stream);
    if (readback && mask && !warmup) {
      const auto previous = Pattern(width, height, encoding, double(previous_id) * displacement);
      for (unsigned i = 0; i < outputs.size(); ++i) {
        if (!(mask & (1u << i))) continue;
        const auto pixels = gpu.ReadTexture(readbacks[i]);
        const double t = arbitrary ? phases.times[i] : (double(i+1) / multiplier);
        const auto target = Pattern(width, height, encoding, displacement * (double(previous_id) + t * double(id - previous_id)));
        const auto old_error = Distance(pixels, previous, width, height, encoding);
        const auto new_error = Distance(pixels, current, width, height, encoding);
        const auto target_error = Distance(pixels, target, width, height, encoding);
        std::cout << " [t=" << t << ",mae=" << target_error << ",old=" << old_error << ",new=" << new_error << "]";
        if (!cut && !replay_targets) {
          Check(target_error < std::min(old_error, new_error), "moving input vs generated picture");
        }
        if (nonuniform_reference_error) {
          const double desired = replay_targets ? (*replay_targets)[i] : nonuniform_times[i];
          const auto reference = Pattern(width, height, encoding, displacement * (double(previous_id) + desired * double(id - previous_id)));
          const auto error = Distance(pixels, reference, width, height, encoding);
          *nonuniform_reference_error += error;
          if (replay_targets) {
            const auto mse = Distance(pixels, reference, width, height, encoding, true);
            *replay_mse += mse;
            std::cout << " [physical_target=" << desired << ",requested=" << t
                      << ",target_mae=" << error << ",target_mse=" << mse << "]";
            continue;
          }
          // Estimate the rendered motion position against analytic reference
          // positions, independent of the requested phase metadata.
          double nearest = 0;
          double nearest_error = 1e100;
          for (unsigned sample = 0; sample <= 50; ++sample) {
            const double phase = double(sample) / 50.;
            const auto oracle = Pattern(width, height, encoding, displacement * (double(previous_id) + phase * double(id - previous_id)));
            const auto candidate = Distance(pixels, oracle, width, height, encoding);
            if (candidate < nearest_error) {
              nearest = phase;
              nearest_error = candidate;
            }
          }
          std::cout << " [requested_target=" << desired << ",rendered_nearest_phase=" << nearest
                    << ",target_mae=" << error << ",nearest_mae=" << nearest_error << "]";
        }
      }
    }
    std::cout << '\n';
    previous_id = id;
  }
};

void Production(Gpu& gpu, const wchar_t* dll, Encoding encoding, bool bgra,
                DXGI_FORMAT storage = DXGI_FORMAT_UNKNOWN, bool expected_views = false,
                std::vector<std::vector<uint8_t>>* reference = nullptr, bool compare = false) {
  namespace fx = renodx::addons::dlss5::temporal_backend::frayxel;
  constexpr UINT width = 512, height = 256;
  const auto format = bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : Format(encoding);
  const auto space = encoding == Encoding::PQ ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
      : encoding == Encoding::SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
      : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  fx::Stream stream;
  Check(stream.Initialize(gpu.queue.Get(), dll, 0), "production initialize");
  Check(stream.Capacity() == 5, "production capacity");
  const auto source_format = storage == DXGI_FORMAT_UNKNOWN ? format : storage;
  auto input = gpu.Texture(width, height, source_format, D3D12_RESOURCE_STATE_COPY_DEST);
  auto upload = gpu.CreateTextureTransfer(input.Get());
  const auto expected_path = source_format == format ? fx::Stream::InputPath::DIRECT
      : expected_views && fx::Stream::CompatibleTypedInputView(source_format, D3D12_RESOURCE_FLAG_NONE)
          ? fx::Stream::InputPath::TYPED_VIEW : fx::Stream::InputPath::COPY;
  size_t reference_index = 0;
  std::array<ComPtr<ID3D12Resource>, FX_MAX_OUTPUTS> targets;
  std::array<TextureTransfer, FX_MAX_OUTPUTS> transfers;
  for (unsigned i = 0; i < targets.size(); ++i) {
    targets[i] = gpu.Texture(width, height, format, D3D12_RESOURCE_STATE_COPY_DEST);
    transfers[i] = gpu.CreateTextureTransfer(targets[i].Get());
  }
  // Deliberately change actual count each group, including a group with no
  // Evaluate (1x) and a subsequent reset. Every phase is checked after submit.
  constexpr std::array<unsigned, 10> counts{2, 5, 1, 0, 3, 5, 2, 4, 1, 5};
  unsigned validated = 0;
  uint64_t present_receipt = 0;
  for (unsigned i = 0; i < counts.size(); ++i) {
    const auto seq = i + 1;
    const auto count = counts[i];
    auto pixels = Pattern(width, height, encoding, 12. * seq);
    if (bgra) {
      for (size_t p = 0; p < pixels.size(); p += 4) std::swap(pixels[p], pixels[p+2]);
    }
    gpu.UploadTexture(input.Get(), upload, pixels.data(), pixels.size(), upload.row_bytes);
    gpu.Transition(input.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const bool warmup_boundary = i == 7;
    // Native SL Present receipts can advance by the displayed group size.
    // A missing *real input*, rather than sparse present receipts, must reset.
    present_receipt += i ? counts[i-1] + 1 : 1;
    const auto real_ordinal = bgra ? seq + (i >= 7 ? 1 : 0) : 0;
    const bool reset = warmup_boundary && !bgra;
    Check(stream.Begin(1, bgra ? present_receipt : seq, seq * 16666667ull, space, reset, false, real_ordinal),
          "production begin on its real input timeline");
    if (!count) {
      gpu.Submit();
      Check(stream.TrackBase(input.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), "production track 1x");
      Check(stream.LastInputPath() == expected_path, "production history-only actual input path");
      gpu.Transition(input.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.Submit();
      continue;
    }
    const bool warmup = i == 0 || warmup_boundary;
    for (unsigned phase = 1; phase <= count; ++phase) {
      const fx::sl_output::PhaseRequest request{gpu.list.Get(), input.Get(), targets[phase-1].Get(), count, phase, reset};
      const auto output = stream.Acquire(request);
      if (stream.SupportsAdditionalHudProtection()) {
        Check(!stream.AdditionalHudProtectionActive(), "product enhancement off before first and all recorded phases");
      }
      if (warmup) {
        Check(!output.image, "production warmup must decline output");
        continue;
      }
      Check(output.image != nullptr, "production actual phase image");
      auto target = targets[phase-1].Get();
      gpu.Transition(output.image, output.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      D3D12_TEXTURE_COPY_LOCATION src{.pResource=output.image,
        .Type=output.footprint ? D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT : D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      if (output.footprint) src.PlacedFootprint = *output.footprint;
      else src.SubresourceIndex = 0;
      Check(bool(output.footprint) == bgra, "production BGRA footprint");
      const D3D12_TEXTURE_COPY_LOCATION dest{.pResource=target,
        .Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex=0};
      gpu.list->CopyTextureRegion(&dest, 0, 0, 0, &src, nullptr);
      gpu.Transition(output.image, D3D12_RESOURCE_STATE_COPY_SOURCE, output.state);
      gpu.Transition(target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(target, transfers[phase-1]);
      gpu.Transition(target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
      ++validated;
    }
    Check(stream.Recorded(), "production records at first actual phase");
    Check(stream.LastInputPath() == expected_path, "production actual input path");
    Check(stream.ValidGroup() == !warmup, "production group mask");
    gpu.Transition(input.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.Submit();
    Check(stream.End(gpu.fence.Get(), gpu.serial, true), "production seals actual GPU fence");
    if (warmup) continue;
    for (unsigned phase = 1; phase <= count; ++phase) {
      auto output = gpu.ReadTexture(transfers[phase-1]);
      if (bgra) {
        for (size_t p = 0; p < output.size(); p += 4) std::swap(output[p], output[p+2]);
      }
      if (reference) {
        if (compare) {
          Check(reference_index < reference->size() && output == (*reference)[reference_index],
                "typed view / copy output differs from identical typed input");
        } else {
          reference->push_back(output);
        }
        ++reference_index;
      }
      const double before = 12. * (seq - 1);
      const double shift = before + 12. * phase / (count + 1);
      const auto target = Pattern(width, height, encoding, shift);
      const auto prev = Pattern(width, height, encoding, before);
      const auto curr = Pattern(width, height, encoding, 12. * seq);
      const double mae = Distance(output, target, width, height, encoding);
      const double older = Distance(output, prev, width, height, encoding);
      const double newer = Distance(output, curr, width, height, encoding);
      std::cout << "production encoding=" << int(encoding) << " bgra=" << bgra
        << " seq=" << seq << " count=" << count << " phase=" << phase << " mae=" << mae
        << " previous=" << older << " current=" << newer << '\n';
      Check(mae < std::min(older, newer), "production actual phase content / history");
    }
  }
  Check(stream.Drain(), "production drain reusable slots");
  Check(!compare || (reference && reference_index == reference->size()), "complete phase equivalence");
  std::cout << "production passed encoding=" << int(encoding) << " bgra=" << bgra
    << " storage=" << static_cast<unsigned>(source_format) << " input_path=" << static_cast<unsigned>(expected_path)
    << " version=" << stream.SdkVersion() << " caps=" << stream.SdkCaps()
    << " exact_phase_comparison=" << (compare ? reference_index : 0)
    << " validated_phases=" << validated << '\n';
}

// Actual SDK phases with a separately captured FP16 layer.  The complete
// color intentionally contains a different, opaque baked image, so mistakenly
// feeding that color into the SDK cannot satisfy the clean-scene oracle.
void SeparatedUi(Gpu& gpu, const wchar_t* dll, Encoding encoding, bool bgra, bool linear_hdr = false, bool hud = true) {
  namespace fx = renodx::addons::dlss5::temporal_backend::frayxel;
  constexpr UINT width = 256, height = 128;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  const auto format = bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : Format(encoding);
  const auto space = encoding == Encoding::PQ ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
      : encoding == Encoding::SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
      : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  fx::Stream stream;
  Check(stream.Initialize(gpu.queue.Get(), dll, 0), "separated UI initialize");
  auto full = gpu.Texture(width, height, format, D3D12_RESOURCE_STATE_COPY_DEST);
  auto scene = gpu.Texture(width, height, format, D3D12_RESOURCE_STATE_COPY_DEST);
  auto layer = gpu.Texture(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
  namespace backend = renodx::addons::dlss5::temporal_backend;
  Check(!backend::IsLinearHdrHostGui(layer.Get()), "raw FP16 capture is not an absolute-light HUD");
  if (linear_hdr) {
    Check(backend::MarkLinearHdrHostGui(layer.Get()) && backend::IsLinearHdrHostGui(layer.Get()),
          "dedicated absolute-light HDR layer");
  }
  auto transfer_full = gpu.CreateTextureTransfer(full.Get());
  auto transfer_scene = gpu.CreateTextureTransfer(scene.Get());
  auto transfer_layer = gpu.CreateTextureTransfer(layer.Get());
  auto desc = full->GetDesc();
  if (!bgra) desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  ComPtr<ID3D12Resource> target;
  Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
      bgra ? D3D12_RESOURCE_STATE_COPY_DEST : uav, nullptr, IID_PPV_ARGS(&target))), "separated UI output");
  auto output_transfer = gpu.CreateTextureTransfer(target.Get());
  const size_t stride = encoding == Encoding::SCRGB ? 8 : 4;
  auto pixels = Pattern(width, height, encoding, 0);
  auto full_pixels = Pattern(width, height, encoding, 120, true);
  auto layer_pixels = std::vector<uint8_t>(size_t(width) * height * 8);
  const std::array<float, 3> ink = linear_hdr ? std::array<float, 3>{-.125f, 2.f, 6.f}
                                             : std::array<float, 3>{.25f, .5f, .75f};
  // Independent CPU ST.2084 oracle. In linear light, the BT.709->BT.2020
  // transform commutes with alpha blending, so the oracle works in BT.2020.
  const auto pq_decode = [](double code) {
    constexpr double m1 = 2610. / 16384, m2 = 2523. / 32, c1 = 3424. / 4096,
                     c2 = 2413. / 128, c3 = 2392. / 128;
    const double x = std::pow(std::clamp(code, 0., 1.), 1 / m2);
    return 10000. * std::pow(std::max(0., x - c1) / (c2 - c3 * x), 1 / m1);
  };
  const auto pq_encode = [](double nits) {
    constexpr double m1 = 2610. / 16384, m2 = 2523. / 32, c1 = 3424. / 4096,
                     c2 = 2413. / 128, c3 = 2392. / 128;
    const double x = std::pow(std::clamp(nits / 10000., 0., 1.), m1);
    return std::pow((c1 + c2 * x) / (1 + c3 * x), m2);
  };
  constexpr double to2020[3][3]{{.627404, .329283, .043313}, {.069097, .919540, .011362},
                               {.016391, .088013, .895595}};
  const auto half = [](float value) { return DirectX::PackedVector::XMConvertFloatToHalf(value); };
  const auto output_channel = [&](const std::vector<uint8_t>& data, size_t pixel, unsigned channel) {
    if (encoding == Encoding::SCRGB) {
      uint16_t value;
      std::memcpy(&value, data.data() + pixel * stride + channel * 2, 2);
      return DirectX::PackedVector::XMConvertHalfToFloat(value);
    }
    if (encoding == Encoding::PQ) {
      uint32_t value;
      std::memcpy(&value, data.data() + pixel * stride, 4);
      return float((value >> (10 * channel)) & 1023) / 1023.f;
    }
    return float(data[pixel * stride + (bgra ? 2 - channel : channel)]) / 255.f;
  };
  unsigned phases = 0;
  // Same clean scene as a second production stream, so not even the SDK's
  // interpolation error may hide an incorrect UI composite.  In particular,
  // the fractional opacity is preserved even on a two-bit-alpha HDR carrier.
  fx::Stream clean;
  Check(clean.Initialize(gpu.queue.Get(), dll, 0), "clean reference initialize");
  for (unsigned seq = 1; seq <= 4; ++seq) {
    pixels = Pattern(width, height, encoding, 12. * seq);
    if (bgra) for (size_t p = 0; p < pixels.size(); p += 4) std::swap(pixels[p], pixels[p+2]);
    for (size_t i = 0; i < size_t(width) * height; ++i) {
      const auto x = i % width;
      const float alpha = x < 64 ? 1.f : x < 128 ? .375f : 0.f;
      const std::array<uint16_t, 4> value{half(ink[0]*alpha), half(ink[1]*alpha), half(ink[2]*alpha), half(alpha)};
      std::memcpy(layer_pixels.data() + i * 8, value.data(), 8);
    }
    gpu.UploadTexture(full.Get(), transfer_full, full_pixels.data(), full_pixels.size(), transfer_full.row_bytes);
    gpu.UploadTexture(scene.Get(), transfer_scene, pixels.data(), pixels.size(), transfer_scene.row_bytes);
    gpu.UploadTexture(layer.Get(), transfer_layer, layer_pixels.data(), layer_pixels.size(), transfer_layer.row_bytes);
    for (auto* image : {full.Get(), scene.Get(), layer.Get()}) gpu.Transition(image, D3D12_RESOURCE_STATE_COPY_DEST, read);
    Check(stream.Begin(1, seq, seq * 16666667ull, space, false, false, 0, hud), "separated begin");
    Check(clean.Begin(1, seq, seq * 16666667ull, space, false, false, 0, hud), "clean begin");
    Check(stream.SetUiLayer(full.Get(), scene.Get(), layer.Get(), read, true), "separated source");
    const auto phase = stream.Acquire({gpu.list.Get(), full.Get(), target.Get(), 1, 1, false});
    const auto control = clean.Acquire({gpu.list.Get(), scene.Get(), target.Get(), 1, 1, false});
    std::vector<uint8_t> result;
    if (seq > 1) {
      Check(phase.image && control.image, "actual separated and clean outputs");
      Check(bgra ? bool(phase.footprint) : phase.image == target.Get(), "exact provider destination");
      const auto copy = [&](const fx::sl_output::PhaseOutput& data) {
        if (data.image != target.Get()) {
          gpu.Transition(data.image, data.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
          if (!bgra) gpu.Transition(target.Get(), uav, D3D12_RESOURCE_STATE_COPY_DEST);
          D3D12_TEXTURE_COPY_LOCATION src{.pResource=data.image,
            .Type=data.footprint ? D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT : D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
          if (data.footprint) src.PlacedFootprint = *data.footprint;
          D3D12_TEXTURE_COPY_LOCATION dst{.pResource=target.Get(), .Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
          gpu.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
          gpu.Transition(data.image, D3D12_RESOURCE_STATE_COPY_SOURCE, data.state);
          if (!bgra) gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, uav);
        }
        const auto initial = bgra ? D3D12_RESOURCE_STATE_COPY_DEST : uav;
        gpu.Transition(target.Get(), initial, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(target.Get(), output_transfer);
        gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, initial);
        gpu.Submit();
        return gpu.ReadTexture(output_transfer);
      };
      result = copy(phase);
      const auto oracle = copy(control);
      const float tolerance = encoding == Encoding::SCRGB ? .004f : encoding == Encoding::PQ ? .0015f : .005f;
      for (size_t i = 0; i < size_t(width) * height; ++i) {
        const auto x = i % width;
        const float alpha = x < 64 ? 1.f : x < 128 ? .375f : 0.f;
        for (unsigned c = 0; c < 3; ++c) {
          const float observed_scene = output_channel(oracle, i, c);
          double expected = observed_scene * (1 - alpha) + ink[c] * alpha;
          if (linear_hdr && encoding == Encoding::PQ && alpha > 0) {
            const double ui_nits = 80. * (to2020[c][0] * ink[0] + to2020[c][1] * ink[1] + to2020[c][2] * ink[2]);
            expected = pq_encode(pq_decode(observed_scene) * (1 - alpha) + ui_nits * alpha);
          }
          Check(std::abs(output_channel(result, i, c)-expected) <= tolerance, "separate phase UI exact alpha composite");
        }
      }
      ++phases;
    } else {
      Check(!phase.image && !control.image, "separated warmup");
    }
    for (auto* image : {full.Get(), scene.Get(), layer.Get()}) gpu.Transition(image, read, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.Submit();
    Check(stream.End(gpu.fence.Get(), gpu.serial, true) && clean.End(gpu.fence.Get(), gpu.serial, true), "retire separated phase");
  }
  Check(stream.Drain() && clean.Drain() && phases == 3, "all separated phases");
  std::cout << "separated_ui encoding=" << int(encoding) << " bgra=" << bgra << " phases=" << phases
    << " linear_hdr=" << linear_hdr << " exact_per_pixel_alpha=1\n";
}

// A real compute evaluator followed by a skipped 1x group requires a
// staging copy on the original direct queue for PRESENT/COPY_DEST input.
void CrossQueueHistory(Gpu& gpu, const Runtime& runtime, const wchar_t* dll, bool typeless = false) {
  namespace fx = renodx::addons::dlss5::temporal_backend::frayxel;
  constexpr UINT width = 512, height = 256;
  constexpr auto space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  ComPtr<ID3D12CommandQueue> compute;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  constexpr D3D12_COMMAND_QUEUE_DESC compute_desc{.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE};
  Check(SUCCEEDED(gpu.device->CreateCommandQueue(&compute_desc, IID_PPV_ARGS(&compute)))
        && SUCCEEDED(gpu.device->CreateCommandAllocator(compute_desc.Type, IID_PPV_ARGS(&allocator)))
        && SUCCEEDED(gpu.device->CreateCommandList(0, compute_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list))),
        "real compute evaluator");
  ComPtr<ID3D12Fence> complete, gate;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&complete)))
        && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))), "queue fences");
  const auto submit_compute = [&](uint64_t value) {
    Check(SUCCEEDED(list->Close()), "compute close");
    ID3D12CommandList* lists[]{list.Get()};
    compute->ExecuteCommandLists(1, lists);
    Check(SUCCEEDED(compute->Signal(complete.Get(), value))
          && SUCCEEDED(complete->SetEventOnCompletion(value, nullptr)), "compute completion");
    Check(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "compute reset");
  };
  fx::Stream stream;
  Check(stream.Initialize(gpu.queue.Get(), dll, 0), "cross-queue initialize");
  auto source = gpu.Texture(width, height, typeless ? DXGI_FORMAT_R8G8B8A8_TYPELESS : DXGI_FORMAT_R8G8B8A8_UNORM,
                            D3D12_RESOURCE_STATE_COPY_DEST);
  auto target = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COPY_DEST);
  auto upload = gpu.CreateTextureTransfer(source.Get());
  auto transfer = gpu.CreateTextureTransfer(target.Get());
  const auto upload_real = [&](unsigned frame) {
    auto pixels = Pattern(width, height, Encoding::SDR, 12. * frame);
    gpu.UploadTexture(source.Get(), upload, pixels.data(), pixels.size(), upload.row_bytes);
  };
  upload_real(1);
  gpu.Transition(source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, read);
  gpu.Submit();
  Check(stream.Begin(1, 1, 16666667, space, false), "compute warmup begin");
  Check(stream.Acquire({list.Get(), source.Get(), target.Get(), 1, 1, false}).image == nullptr,
        "compute warmup only");
  Check(stream.Recorded(), "compute SDK history");
  Check(stream.LastInputPath() == (typeless ? fx::Stream::InputPath::TYPED_VIEW : fx::Stream::InputPath::DIRECT),
        "cross-queue initial input path");
  submit_compute(1);
  Check(stream.End(complete.Get(), 1, true) && stream.Drain(), "initial compute history retired");

  // A texture the physical D3D12 device accepts but the actual loaded SDK
  // rejects. Confirm this through its format API instead of mocking HRESULTs.
  constexpr DXGI_FORMAT rejected_format = DXGI_FORMAT_R32_FLOAT;
  FxRtConfig config{sizeof(config), FXRT_FLOW, FXRT_STANDARD, 0, nullptr, 0, FX_LUMA_FLOAT16};
  FxRtStream12* query = nullptr;
  Check(runtime.api.create(compute.Get(), &config, 0, &query) == FXRT_OK && query, "format query stream");
  uint32_t flags = 0;
  const int result = runtime.api.queryFormat(query, rejected_format, &flags);
  runtime.api.destroy(query);
  Check(result != FXRT_OK || !(flags & FX_FORMAT_INPUT), "actual unsupported format");
  std::array<ComPtr<ID3D12Resource>, FXRT_SLOT_COUNT> rejected;
  for (auto& image : rejected)
    image = gpu.Texture(width, height, rejected_format, D3D12_RESOURCE_STATE_COPY_DEST);

  // Keep the actual owner copies pending while giving End an already
  // completed but unrelated compute fence, as the SL caller may do.
  Check(SUCCEEDED(gpu.queue->Wait(gate.Get(), 1)), "hold owner copies");
  bool all_rejected = true, copies_pending = true, exhausted = false;
  for (uint32_t i = 0; i < rejected.size(); ++i) {
    const bool began = stream.Begin(1, 2 + i, 33333334 + 16666667ull * i, space, false, true);
    const bool tracked = began && stream.TrackBase(rejected[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST);
    const bool ended = stream.End(complete.Get(), 1, false);
    all_rejected &= began && !tracked && ended;
    copies_pending &= !stream.InputsRetired();
  }
  exhausted = !stream.Begin(1, 2 + rejected.size(), 100000002, space, false, true);
  // Always release the queue before evaluating the assertions. A failing
  // regression must not leave the display adapter waiting on this test.
  Check(SUCCEEDED(gate->Signal(1)), "release held owner copies");
  gpu.Submit();
  Check(all_rejected, "all unsupported 1x groups rejected");
  Check(copies_pending && exhausted, "owner copies pin slots until their actual queue fence");
  Check(stream.InputsRetired() && stream.Drain(), "failed copies retired after owner completion");

  // The same crossed path must resume on a supported image. Seed history
  // through a real direct copy plus the local compute SDK update, then read
  // the next real intermediate phase. Its closest image is the midpoint,
  // not either source and not the warmup image.
  gpu.Transition(source.Get(), read, D3D12_RESOURCE_STATE_COPY_DEST);
  upload_real(6);
  gpu.Submit();
  Check(stream.Begin(1, 6, 100000002, space, false), "valid history seed begin");
  Check(stream.TrackBase(source.Get(), D3D12_RESOURCE_STATE_COPY_DEST), "valid staged 1x");
  Check(stream.LastInputPath() == fx::Stream::InputPath::DIRECT, "owner staging still required for compute");
  Check(stream.End(complete.Get(), 1, true), "valid staged 1x already sealed");
  gpu.Submit();
  Check(stream.Drain(), "valid staged 1x retired");
  upload_real(7);
  gpu.Transition(source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, read);
  gpu.Submit();
  Check(stream.Begin(1, 7, 116666669, space, false), "next compute group");
  const auto phase = stream.Acquire({list.Get(), source.Get(), target.Get(), 1, 1, false});
  Check(phase.image && stream.ValidGroup(), "valid phase after rejected copy");
  D3D12_RESOURCE_BARRIER transitions[1]{};
  transitions[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  transitions[0].Transition = {phase.image, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                               phase.state, D3D12_RESOURCE_STATE_COPY_SOURCE};
  list->ResourceBarrier(1, transitions);
  list->CopyResource(target.Get(), phase.image);
  std::swap(transitions[0].Transition.StateBefore, transitions[0].Transition.StateAfter);
  list->ResourceBarrier(1, transitions);
  submit_compute(2);
  Check(stream.End(complete.Get(), 2, true) && stream.Drain(), "valid phase retired");
  gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(target.Get(), transfer);
  gpu.Submit();
  const auto observed = gpu.ReadTexture(transfer);
  const auto previous = Distance(observed, Pattern(width, height, Encoding::SDR, 72.), width, height, Encoding::SDR);
  const auto current = Distance(observed, Pattern(width, height, Encoding::SDR, 84.), width, height, Encoding::SDR);
  const auto midpoint = Distance(observed, Pattern(width, height, Encoding::SDR, 78.), width, height, Encoding::SDR);
  Check(midpoint < std::min(previous, current), "cross-queue recovery uses real adjacent history");
  std::cout << "cross-queue rejected=" << FXRT_SLOT_COUNT << " pinned=" << copies_pending << " exhausted=" << exhausted
            << " retired=1 midpoint=" << midpoint << " previous=" << previous << " current=" << current << '\n';
}


void TypedViewSlots(Gpu& gpu, const wchar_t* dll, bool exercise_hud = false) {
  namespace fx = renodx::addons::dlss5::temporal_backend::frayxel;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  constexpr UINT width = 512, height = 256;
  fx::Stream stream;
  Check(stream.Initialize(gpu.queue.Get(), dll, 0) && stream.SupportsTypedViews(), "typed slots initialize");
  struct Work {
    ComPtr<ID3D12Resource> source, target;
    TextureTransfer upload, transfer;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
  };
  std::array<Work, FXRT_SLOT_COUNT> work;
  for (unsigned i = 0; i < work.size(); ++i) {
    auto& w = work[i];
    w.source = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_TYPELESS, D3D12_RESOURCE_STATE_COPY_DEST);
    w.target = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COPY_DEST);
    w.upload = gpu.CreateTextureTransfer(w.source.Get());
    w.transfer = gpu.CreateTextureTransfer(w.target.Get());
    Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&w.allocator)))
        && SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, w.allocator.Get(), nullptr,
                                                   IID_PPV_ARGS(&w.list))), "separate in-flight list");
    const auto pixels = Pattern(width, height, Encoding::SDR, 12. * (i + 1));
    gpu.UploadTexture(w.source.Get(), w.upload, pixels.data(), pixels.size(), w.upload.row_bytes);
    gpu.Transition(w.source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, read);
    gpu.Submit();
  }
  ComPtr<ID3D12Fence> gate, retire;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))
      && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&retire))), "typed slots fences");
  struct ReleaseGate {
    ID3D12Fence* fence;
    ~ReleaseGate() { fence->Signal(1); }
  } release{gate.Get()};
  Check(SUCCEEDED(gpu.queue->Wait(gate.Get(), 1)), "hold actual GPU reads");
  bool all_recorded = true;
  unsigned submitted = 0;
  for (unsigned i = 0; i < work.size(); ++i) {
    auto& w = work[i];
    const bool began = (i == 0
        ? stream.Begin(1, i + 1, 16666667ull * (i + 1), space, false, true)
        : stream.Begin(1, i + 1, 16666667ull * (i + 1), space, false, true, 0, exercise_hud && i % 2 == 1));
    if (!began) {
      all_recorded = false;
      break;
    }
    const auto output = stream.Acquire({w.list.Get(), w.source.Get(), w.target.Get(), 1, 1, false});
    if (exercise_hud) {
      all_recorded &= stream.SupportsAdditionalHudProtection()
          && stream.AdditionalHudProtectionActive() == (i % 2 == 1);
    }
    all_recorded &= stream.Recorded() && stream.LastInputPath() == fx::Stream::InputPath::TYPED_VIEW
        && (i == 0 ? !output.image : output.image && stream.ValidGroup());
    if (output.image) {
      D3D12_RESOURCE_BARRIER barrier{};
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      barrier.Transition = {output.image, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                            output.state, D3D12_RESOURCE_STATE_COPY_SOURCE};
      w.list->ResourceBarrier(1, &barrier);
      w.list->CopyResource(w.target.Get(), output.image);
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
      w.list->ResourceBarrier(1, &barrier);
    }
    Check(SUCCEEDED(w.list->Close()), "typed slots list close");
    ID3D12CommandList* lists[]{w.list.Get()};
    gpu.queue->ExecuteCommandLists(1, lists);
    Check(SUCCEEDED(gpu.queue->Signal(retire.Get(), i + 1)), "typed slots submitted fence");
    ++submitted;
    all_recorded &= stream.End(retire.Get(), i + 1, true);
    // The fixture no longer owns this input: the production slot must hold
    // the original typeless resource until the real GPU reader is finished.
    w.source.Reset();
  }
  const bool pinned = !stream.InputsRetired() && retire->GetCompletedValue() == 0;
  const bool exhausted = !stream.Begin(1, work.size() + 1, 16666667ull * (work.size() + 1), space, false, true);
  Check(SUCCEEDED(gate->Signal(1)), "release typed slots");
  gpu.Submit();
  Check(all_recorded && submitted == work.size() && pinned && exhausted, "three actual typed input slots remain pinned");
  Check(stream.InputsRetired() && stream.Drain(), "typed input slots retire");
  for (unsigned i = 1; i < work.size(); ++i) {
    auto& w = work[i];
    gpu.Transition(w.target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(w.target.Get(), w.transfer);
    gpu.Submit();
    const auto pixels = gpu.ReadTexture(w.transfer);
    const double shift = 12. * (i + .5);
    const auto error = Distance(pixels, Pattern(width, height, Encoding::SDR, shift), width, height, Encoding::SDR);
    const auto prev = Distance(pixels, Pattern(width, height, Encoding::SDR, shift - 6), width, height, Encoding::SDR);
    const auto next = Distance(pixels, Pattern(width, height, Encoding::SDR, shift + 6), width, height, Encoding::SDR);
    Check(error < std::min(prev, next), "retired typed slot produced correct history");
    std::cout << "typed-slot phase=" << i << " mae=" << error << " prev=" << prev << " next=" << next << '\n';
  }
  Check(stream.Begin(1, work.size() + 1, 16666667ull * (work.size() + 1), space, false, true),
        "typed slot reusable after retirement");
  Check(stream.End(nullptr, 0, false) && stream.Drain(), "unused next slot ends cleanly");
  std::cout << "typed-slots submitted=" << submitted << " pinned=" << pinned << " exhausted=" << exhausted << '\n';
}

void TypedViews(Runtime& rt, Gpu& gpu, const wchar_t* dll, bool legacy) {
  namespace fx = renodx::addons::dlss5::temporal_backend::frayxel;
  FxRtCaps caps{sizeof(caps)};
  rt.Expect(rt.api.getCaps(gpu.queue.Get(), &caps), FXRT_OK, "typed SDK capability");
  const bool views = rt.views && (caps.flags & FXRT_CAP_TYPED_VIEWS);
  Check(legacy ? !views : views && rt.version >= 0x00080003u, "actual SDK version and typed view capability");
  std::cout << "typed-sdk version=" << rt.version << " caps=" << caps.flags << " views=" << views << '\n';
  for (const auto [encoding, bgra] : std::array<std::pair<Encoding, bool>, 4>{{
        {Encoding::SDR, false}, {Encoding::SDR, true}, {Encoding::PQ, false}, {Encoding::SCRGB, false}}}) {
    const auto typeless = TypelessFormat(encoding, bgra);
    Check(fx::Stream::CompatibleTypedInputView(typeless, D3D12_RESOURCE_FLAG_NONE)
        && !fx::Stream::CompatibleTypedInputView(typeless, D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE),
        "DENY_SHADER_RESOURCE selects no typed view (descriptor policy, not valid color allocation)");
    std::vector<std::vector<uint8_t>> reference;
    Production(gpu, dll, encoding, bgra, DXGI_FORMAT_UNKNOWN, views, &reference);
    Production(gpu, dll, encoding, bgra, typeless, views, &reference, true);
    if (encoding == Encoding::SDR) {
      const auto srgb = bgra ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
      Check(!fx::Stream::CompatibleTypedInputView(srgb, D3D12_RESOURCE_FLAG_NONE), "typed SRGB requires copy");
      Production(gpu, dll, encoding, bgra, srgb, views, &reference, true);
    }
    if (views) {
      // A separate SDK invocation proves its explicit-view arbitrary phases
      // and zero-output history contract, unlike the uniform SL request.
      Stream stream(rt, gpu, 512, 256, encoding, FXRT_STANDARD, true, true, bgra);
      stream.Run(1, 2, false, true);
      stream.Run(2, 1, false, true);
      stream.Run(3, 4, false, true, false, true);
    }
  }
  if (views) {
    TypedViewSlots(gpu, dll);
    CrossQueueHistory(gpu, rt, dll, true);
  }
  std::cout << "PASS: typed SDK view/update and legacy color copy paths\n";
}

// Offline replay of actual observed target-phase geometry (only as a clock
// oracle). Both algorithms see identical analytic content endpoints. The
// forecast is recorded beforehand from past groups, not recomputed using the
// target group. Never use this fixture's observed finite-group timing in live
// production as if it were a known future display target.
void ReplayPhysicalPhases(Runtime& rt, Gpu& gpu, const wchar_t* path) {
  std::ifstream input{std::filesystem::path(path)};
  Check(bool(input), "phase replay schedule");
  std::string name;
  unsigned factor;
  double displacement;
  unsigned rows = 0;
  const auto valid = [](const std::vector<float>& times) {
    return !times.empty() && times.front() > 0 && times.back() < 1
        && std::adjacent_find(times.begin(), times.end(), std::greater_equal<float>{}) == times.end();
  };
  while (input >> name >> factor >> displacement) {
    Check(factor >= 2 && factor <= 6 && displacement > 0 && displacement <= 64, "physical phase input");
    std::vector<float> targets(factor - 1), predicted(factor - 1);
    for (auto& t : targets) input >> t;
    for (auto& t : predicted) input >> t;
    Check(input.good() && valid(targets) && valid(predicted), "strict physical phase schedule");
    for (const bool arbitrary : {false, true}) {
      Stream stream(rt, gpu, 512, 256, Encoding::PQ, FXRT_STANDARD, true);
      double mae = 0, mse = 0;
      std::cout << "physical-study case=" << name << " factor=" << factor << " explicit=" << arbitrary << '\n';
      stream.Run(1, 2, false, true, false, false, nullptr, nullptr, nullptr, nullptr, displacement);
      stream.Run(2, factor, false, true, false, arbitrary, nullptr, &mae, &targets,
                 arbitrary ? &predicted : nullptr, displacement, &mse);
      std::cout << "physical-study-result case=" << name << " factor=" << factor
                << " displacement=" << displacement << " explicit=" << arbitrary
                << " target_mae=" << mae / (factor - 1) << " target_mse=" << mse / (factor - 1) << '\n';
    }
    ++rows;
  }
  Check(input.eof() && rows != 0, "complete physical phase replay");
  std::cout << "physical-study-complete groups=" << rows << '\n';
}

// Real GPU SDKs receive the same complete history. Each protected or stock
// phase is compared byte-for-byte with its independently recorded reference.
void HudProtection(Runtime& rt, Gpu& gpu, const wchar_t* dll, const wchar_t* stock_path) {
  Runtime stock(stock_path);
  FxRtCaps caps{sizeof(caps)};
  rt.Expect(rt.api.getCaps(gpu.queue.Get(), &caps), FXRT_OK, "HUD protection capability");
  // The legacy Nexus 0.8.3 extension predates the upstream use of bit 12.
  const uint32_t hud_cap = (rt.version == 0x00080003u ? (1u << 12) : FXRT_CAP_NEXUS_HUD_PROTECTION);
  Check(rt.hud && (caps.flags & hud_cap) != 0, "HUD protection extension");
  unsigned phases = 0, different = 0;
  for (const auto encoding : {Encoding::SDR, Encoding::PQ, Encoding::SCRGB}) {
    Stream switched(rt, gpu, 512, 256, encoding, FXRT_STANDARD, true);
    Stream enabled(rt, gpu, 512, 256, encoding, FXRT_STANDARD, true);
    Stream original(stock, gpu, 512, 256, encoding, FXRT_STANDARD, true);
    constexpr std::array<unsigned, 6> factors{2, 3, 6, 2, 4, 3};
    for (unsigned i = 0; i < factors.size(); ++i) {
      const unsigned rate = factors[i];
      const uint64_t id = i + 1;
      const bool protect = i % 2 == 0;
      auto source = Pattern(512, 256, encoding, double(id) * 12.);
      // Thin stationary bright strokes over actual moving background.
      for (unsigned y = 108; y < 148; ++y) for (unsigned x = 230; x < 282; ++x) {
        if (!(x == 231 || x == 280 || y == 109 || y == 146 || (x > 250 && x < 254))) continue;
        const size_t offset = (size_t(y) * 512 + x) * (encoding == Encoding::SCRGB ? 8 : 4);
        if (encoding == Encoding::SCRGB) {
          const uint16_t value = DirectX::PackedVector::XMConvertFloatToHalf(2.5f);
          for (unsigned c = 0; c < 3; ++c) std::memcpy(source.data() + offset + 2*c, &value, sizeof(value));
        } else if (encoding == Encoding::PQ) {
          const uint32_t value = 0xc0000000u | 750u | (750u << 10) | (750u << 20);
          std::memcpy(source.data() + offset, &value, sizeof(value));
        } else {
          for (unsigned c = 0; c < 3; ++c) source[offset+c] = 255;
        }
      }
      rt.Expect(rt.hud(switched.stream, protect ? 1u : 0u), FXRT_OK, "live HUD toggle");
      switched.Run(id, rate, false, true, false, false, &source, nullptr, nullptr, nullptr, 12., nullptr, true);
      enabled.Run(id, rate, false, true, false, false, &source);
      original.Run(id, rate, false, true, false, false, &source);
      if (id == 1) continue;
      for (unsigned j = 0; j + 1 < rate; ++j) {
        const auto actual = gpu.ReadTexture(switched.readbacks[j]);
        const auto on = gpu.ReadTexture(enabled.readbacks[j]);
        const auto off = gpu.ReadTexture(original.readbacks[j]);
        Check(actual == (protect ? on : off), "switched output compared to exact reference");
        different += on != off;
        ++phases;
      }
      std::cout << "hud-switch encoding=" << int(encoding) << " multiplier=" << rate << " enabled=" << protect
                << " previous=" << id-1 << " current=" << id << " exact_phases=" << rate-1 << '\n';
    }
  }
  Check(different != 0, "test contains actual enhanced HUD behavior");
  std::cout << "hud-switch verified_phases=" << phases << " actual_on_off_differences=" << different << '\n';
  // Actual production wrapper keeps queued resources and genuine UI layers.
  TypedViewSlots(gpu, dll, true);
  SeparatedUi(gpu, dll, Encoding::SDR, false, false, false);
  SeparatedUi(gpu, dll, Encoding::PQ, false, false, false);
  // Same 4K continuous fixture as the existing 6x benchmark. Keep one
  // steady stock and one enhanced 3x comparison; the 6x enhanced result
  // is also available through the ordinary -UHD entry.
  for (const auto variant : {FXRT_STANDARD, FXRT_BALANCED, FXRT_PERFORMANCE}) {
    for (const auto rate : {3u, 6u}) for (const bool protect : {false, true}) {
      Stream stream(rt, gpu, 3840, 2160, Encoding::SDR, variant, false);
      rt.Expect(rt.hud(stream.stream, protect ? 1u : 0u), FXRT_OK, "performance HUD toggle");
      const auto a = Pattern(3840, 2160, Encoding::SDR, 0.);
      const auto b = Pattern(3840, 2160, Encoding::SDR, 12.);
      std::cout << "hud-perf variant=" << variant << " multiplier=" << rate << " enabled=" << protect << '\n';
      for (uint64_t id = 1; id <= 26; ++id) stream.Run(id, rate, false, false, false, false, id % 2 ? &a : &b);
    }
  }
  std::cout << "PASS: exact stock/default HUD hot switching, submitted slots, separate layers and timing\n";
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    Check(argc == 3 || (argc == 4 && (std::wstring(argv[2]) == L"6" || std::wstring(argv[2]) == L"9")),
          "usage: frayxel_gpu <absolute SDK DLL> <0 quality / 1 1080p / 2 4K / 3 production / 4 cross-queue / 5 explicit nonuniform phases / 6 physical phase replay / 7 typed views / 8 legacy views / 9 HUD protection> [schedule or stock DLL]");
    Runtime rt(argv[1]);
    Gpu gpu(true);
    if (std::wstring(argv[2]) == L"9") {
      Check(argc == 4, "HUD protection requires original stock SDK DLL");
      HudProtection(rt, gpu, argv[1], argv[3]);
      return 0;
    }
    if (std::wstring(argv[2]) == L"7" || std::wstring(argv[2]) == L"8") {
      TypedViews(rt, gpu, argv[1], std::wstring(argv[2]) == L"8");
      return 0;
    }
    if (std::wstring(argv[2]) == L"6") {
      Check(argc == 4, "physical phase replay requires schedule");
      ReplayPhysicalPhases(rt, gpu, argv[3]);
      return 0;
    }
    if (std::wstring(argv[2]) == L"4") {
      CrossQueueHistory(gpu, rt, argv[1]);
      return 0;
    }
    if (std::wstring(argv[2]) == L"3") {
      namespace fx = renodx::addons::dlss5::temporal_backend::frayxel;
      fx::Stream probe;
      Check(probe.Initialize(gpu.queue.Get(), argv[1], 0), "production SDK capability probe");
      const bool extension = rt.hud != nullptr;
      Check(probe.SupportsAdditionalHudProtection() == extension, "Nexus HUD extension discovery");
      if (extension && probe.SupportsTypedViews()) TypedViewSlots(gpu, argv[1], true);
      std::cout << "production_sdk version=" << probe.SdkVersion() << " caps=" << probe.SdkCaps()
                << " enhanced_hud=" << extension << '\n';
      Production(gpu, argv[1], Encoding::SDR, false);
      Production(gpu, argv[1], Encoding::SDR, true);
      Production(gpu, argv[1], Encoding::PQ, false);
      Production(gpu, argv[1], Encoding::SCRGB, false);
      SeparatedUi(gpu, argv[1], Encoding::SDR, false);
      SeparatedUi(gpu, argv[1], Encoding::SDR, true);
      SeparatedUi(gpu, argv[1], Encoding::PQ, false);
      SeparatedUi(gpu, argv[1], Encoding::SCRGB, false);
      SeparatedUi(gpu, argv[1], Encoding::PQ, false, true);
      SeparatedUi(gpu, argv[1], Encoding::SCRGB, false, true);
      return 0;
    }
    FxRtCaps caps{sizeof(FxRtCaps)};
    rt.Expect(rt.api.getCaps(gpu.queue.Get(), &caps), FXRT_OK, "caps");
    Check(caps.maxFlowMultiplier == 6 && (caps.flags & FXRT_CAP_PHASES) && (caps.flags & FXRT_CAP_TIMING),
        "6x, arbitrary phases and timing capability");
    std::cout << "caps flags=" << caps.flags << " max_flow=" << caps.maxFlowMultiplier << '\n';
    if (std::wstring(argv[2]) == L"5") {
      // Isolate phase choice: same input pair, SDK profile and encoding.
      for (const auto variant : {FXRT_STANDARD, FXRT_BALANCED, FXRT_PERFORMANCE}) {
        for (const auto encoding : {Encoding::SDR, Encoding::PQ, Encoding::SCRGB}) {
          double uniform_error = 0, explicit_error = 0;
          for (const bool arbitrary : {false, true}) {
            std::cout << "phase-study variant=" << variant << " encoding=" << int(encoding)
                      << " explicit=" << arbitrary << '\n';
            Stream stream(rt, gpu, 512, 256, encoding, variant, true);
            stream.Run(1, 2, false, true);
            stream.Run(2, 4, false, true, false, arbitrary, nullptr,
                       arbitrary ? &explicit_error : &uniform_error);
          }
          std::cout << "phase-study-result variant=" << variant << " encoding=" << int(encoding)
                    << " uniform_target_mae=" << uniform_error / 3.
                    << " explicit_target_mae=" << explicit_error / 3.
                    << " improved=" << (explicit_error < uniform_error) << '\n';
        }
      }
      return 0;
    }
    for (const auto variant : {FXRT_STANDARD, FXRT_BALANCED, FXRT_PERFORMANCE}) {
      const auto mode = std::wstring(argv[2]);
      const bool perf = mode != L"0";
      const UINT width = mode == L"2" ? 3840 : perf ? 1920 : 512;
      const UINT height = mode == L"2" ? 2160 : perf ? 1080 : 256;
      for (const auto encoding : {Encoding::SDR, Encoding::PQ, Encoding::SCRGB}) {
        if (perf && encoding != Encoding::SDR) continue;
        std::cout << "variant=" << variant << " encoding=" << int(encoding)
          << " size=" << width << "x" << height << '\n';
        Stream stream(rt, gpu, width, height, encoding, variant, !perf);
        if (perf) {
          const auto a = Pattern(width, height, encoding, 0.);
          const auto b = Pattern(width, height, encoding, 12.);
          for (uint64_t id = 1; id <= 26; ++id) {
            stream.Run(id, 6, false, false, false, false, (id % 2 ? &a : &b));
          }
          continue;
        }
        stream.Run(1, 2, false, !perf);
        const std::array<unsigned, 8> factors{2, 6, 3, 5, 4, 1, 6, 2};
        for (unsigned i = 0; i < factors.size(); ++i) {
          stream.Run(i + 2, factors[i], false, !perf);
        }
        stream.Run(10, 4, false, !perf, false, true);
        stream.Run(11, 3, false, !perf, true);
        stream.Run(12, 3, true, !perf);
        stream.Run(13, 6, false, !perf);
      }
    }
    std::cout << "PASS: 6x and variable-count sequence on physical NVIDIA D3D12 GPU\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
