/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include <bcrypt.h>
#include <d3d12sdklayers.h>
#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#if defined(NR_NEXUS_TEST_HDR_TRUEHDR)
#include <chrono>
#include <optional>
#include <thread>

#include <hdr/truehdr.hpp>
#endif
#include <hdr/pass.hpp>
#include "d3d12_test_gpu.hpp"

#pragma comment(lib, "bcrypt.lib")

int wmain(int argc, wchar_t** argv) try {
  using d3d12_test::Check;
  using DirectX::PackedVector::XMConvertFloatToHalf;
  using DirectX::PackedVector::XMConvertHalfToFloat;
  using Microsoft::WRL::ComPtr;
  using renodx::addons::dlss5::hdr::PassDx12;
  using renodx::addons::dlss5::hdr::PassSettings;
  namespace backend = renodx::addons::dlss5::temporal_backend;
  Check(argc == 2 || argc == 3 || argc == 6, "expected warp, nvidia, amd or intel, optional NVIDIA benchmark [RGBA8.raw width height]");
  const auto adapter = std::wstring_view(argv[1]);
  const UINT vendor = adapter == L"nvidia" ? 0x10DEu : adapter == L"amd" ? 0x1002u : adapter == L"intel" ? 0x8086u : 0u;
  const bool hardware = vendor != 0;
  const bool benchmark = argc >= 3;
  const bool replay = argc == 6;
  const char* evidence = hardware ? "NATIVE_GPU + MOCK TrueHDR texture" : "WARP + MOCK TrueHDR texture";
  Check(hardware || adapter == L"warp", "unknown HDR pass adapter");
  Check(!benchmark || (adapter == L"nvidia" && std::wstring_view(argv[2]) == L"benchmark"), "invalid benchmark selection");
  ComPtr<ID3D12Debug> debug;
  if (!benchmark && SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
    debug->EnableDebugLayer();
  }
  d3d12_test::Gpu gpu(hardware, 8, 8, &D3D12CreateDevice, D3D12_COMMAND_LIST_TYPE_DIRECT, vendor);
  // Confirm the actual created device, not just the enumerated DXGI adapter.
  if (hardware) {
    const LUID device_luid = gpu.device->GetAdapterLuid();
    ComPtr<IDXGIAdapter1> actual_adapter;
    DXGI_ADAPTER_DESC1 actual_desc{};
    Check(SUCCEEDED(gpu.factory->EnumAdapterByLuid(device_luid, IID_PPV_ARGS(&actual_adapter)))
              && SUCCEEDED(actual_adapter->GetDesc1(&actual_desc)),
          "created device adapter identity");
    Check(actual_desc.VendorId == vendor && (actual_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0,
          "created device vendor and hardware identity");
    std::cout << "adapter_vendor=0x" << std::hex << actual_desc.VendorId << " device=0x" << actual_desc.DeviceId
              << " luid=" << static_cast<uint32_t>(device_luid.HighPart) << ':' << device_luid.LowPart << std::dec << '\n';
  }
  ComPtr<ID3D12InfoQueue> messages;
  if (debug) {
    Check(SUCCEEDED(gpu.device.As(&messages)), "debug message queue");
  }
  PassDx12 pass;
  constexpr auto pq = DXGI_FORMAT_R10G10B10A2_UNORM;
  constexpr auto scrgb = DXGI_FORMAT_R16G16B16A16_FLOAT;
  constexpr auto rgba = DXGI_FORMAT_R8G8B8A8_UNORM;
  constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
  Check(FAILED(pass.Prepare(nullptr, pq)) && FAILED(pass.Prepare(gpu.device.Get(), DXGI_FORMAT_D32_FLOAT)),
        "ineligible startup target");
  Check(pass.Prepare(gpu.device.Get(), pq) == S_OK && !pass.ScratchBytes(), "warm-up without HAnS surfaces");
  const auto target = [&](UINT w, UINT h, DXGI_FORMAT format) {
    ComPtr<ID3D12Resource> texture;
    Check(SUCCEEDED(backend::AllocateVideoColor(gpu.device.Get(), {w, h}, format, &texture)), "output color");
    return texture;
  };
  const auto upload = [&](ID3D12Resource* destination, const auto& pixels) {
    auto transfer = gpu.CreateTextureTransfer(destination);
    gpu.Transition(destination, common, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(destination, transfer, reinterpret_cast<const uint8_t*>(pixels.data()),
                      pixels.size() * sizeof(pixels.front()), transfer.row_bytes);
    gpu.Transition(destination, D3D12_RESOURCE_STATE_COPY_DEST, common);
  };
  const auto read = [&]<class Pixel>(ID3D12Resource* texture, Pixel) {
    auto transfer = gpu.CreateTextureTransfer(texture);
    gpu.Transition(texture, common, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(texture, transfer);
    gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, common);
    gpu.Submit();
    Check(gpu.fence->GetCompletedValue() == gpu.serial && gpu.device->GetDeviceRemovedReason() == S_OK,
          "readback fence completion");
    const auto bytes = gpu.ReadTexture(transfer);
    std::vector<Pixel> result(bytes.size() / sizeof(Pixel));
    std::memcpy(result.data(), bytes.data(), bytes.size());
    return result;
  };
  const auto to_pq_code = [](double nits) {
    const double x = std::pow(nits / 10000., 2610. / 16384.);
    return std::pow((3424. + 2413. * 32. * x) / (4096. + 2392. * 32. * x), 2523. / 32.) * 1023.;
  };
  using Half = std::array<uint16_t, 4>;
  const auto nits = [](const Half& pixel, UINT channel = 0) { return XMConvertHalfToFloat(pixel[channel]) * 80.f; };
  if (!benchmark) {
    using renodx::addons::dlss5::hdr::HostGuiDomainDx12;
    HostGuiDomainDx12 renderer;
    PassDx12 clean_pass;
    constexpr UINT side = 8;
    auto clean = gpu.Texture(side, side, rgba);
    const std::vector<uint32_t> clean_pixels(side * side, 0xff000000u);
    upload(clean.Get(), clean_pixels);
    auto captured_gui = target(side, side, scrgb);
    auto converted_gui = target(side, side, scrgb);
    std::vector<Half> gui_pixels(side * side, Half{});
    const auto half4 = [](float r, float g, float b, float a) {
      return Half{XMConvertFloatToHalf(r), XMConvertFloatToHalf(g), XMConvertFloatToHalf(b), XMConvertFloatToHalf(a)};
    };
    // True stored-value premultiplied white and 50% sRGB grey at alpha=.5.
    gui_pixels[1] = half4(.5f,.5f,.5f,.5f);
    gui_pixels[2] = half4(.25f,.25f,.25f,.5f);
    gui_pixels[3] = half4(1.f,1.f,1.f,1.f);
    upload(captured_gui.Get(), gui_pixels);
    auto neural = target(side, side, scrgb);
    const std::vector<Half> neural_pixels(side * side, half4(5.f,5.f,5.f,1.f));
    upload(neural.Get(), neural_pixels);
    for (const uint32_t encoding : {1u, 2u}) {
      const auto fmt = encoding == 1u ? pq : scrgb;
      auto clean_hdr = target(side, side, fmt);
      auto complete = target(side, side, fmt);
      for (const uint32_t mode : {1u, 2u, 3u}) {
        backend::VideoFrameDx12 source_frame{.queue = gpu.queue.Get(), .commands = gpu.list.Get(),
                                             .input = clean.Get(), .output = clean_hdr.Get()};
        const PassSettings options{.mode = mode, .output = encoding, .paper_white_nits = 203.f};
        // Mode 3 uses a known actual GPU auxiliary; this is not SDK inference.
        Check(clean_pass.Record(source_frame, options, mode == 3 ? neural.Get() : nullptr) == S_OK, "one clean scene transform");
        auto full = source_frame;
        full.output = complete.Get();
        const HostGuiDomainDx12::Parameters params{3, 0, 203.f, encoding};
        Check(FAILED(renderer.Prepare(full, clean_hdr.Get(), captured_gui.Get(), captured_gui.Get(), params)),
              "GUI renderer refuses source/output alias before recording");
        Check(renderer.Prepare(full, clean_hdr.Get(), captured_gui.Get(), converted_gui.Get(), params) == S_OK,
              "actual host SDR GUI domain prepared");
        renderer.RecordPrepared(full, clean_hdr.Get(), captured_gui.Get(), converted_gui.Get(), params);
        const auto payload = read(converted_gui.Get(), Half{});
        Check(payload[0] == Half{} && payload[1][3] == XMConvertFloatToHalf(.5f)
                  && std::abs(nits(payload[1]) - 101.5f) < .1f
                  && std::abs(nits(payload[2]) - 21.725f) < .1f
                  && std::abs(nits(payload[3]) - 203.f) < .15f, "SDR GUI unpremultiply EOTF reference scaling and alpha");
        if (encoding == 1u) {
          const auto scene = read(clean_hdr.Get(), 0u);
          const auto base = read(complete.Get(), 0u);
          Check(base[0] == scene[0] && base[3] >> 30 == scene[3] >> 30
                    && std::abs(static_cast<double>(base[3] & 1023u) - to_pq_code(203.0)) <= 1.,
                "PQ opaque UI paper white and exact uncovered scene");
          // Compare decoded source scene plus the actual rounded linear payload.
          const auto pq_to_nits = [](double code) {
            const double p = std::pow(code / 1023., 32. / 2523.);
            return 10000. * std::pow(std::max(p - 3424. / 4096., 0.) /
                       (2413. * 32. / 4096. - (2392. * 32. / 4096.) * p), 16384. / 2610.);
          };
          Check(std::abs(static_cast<double>(base[1] & 1023u)
                     - to_pq_code(pq_to_nits(scene[1] & 1023u) * .5 + nits(payload[1]))) <= 1.,
                "PQ composition in absolute light, not stored-code alpha");
        } else {
          const auto scene = read(clean_hdr.Get(), Half{});
          const auto base = read(complete.Get(), Half{});
          Check(base[0] == scene[0] && base[3][3] == scene[3][3]
                    && std::abs(nits(base[1]) - (nits(scene[1]) * .5f + nits(payload[1]))) < .2f
                    && std::abs(nits(base[3]) - 203.f) < .15f, "scRGB real composition and exact uncovered scene");
        }
        clean_pass.RetireBuffers();
      }
    }
    // Both native HDR directions: already absolute scene transfer, no SDR
    // reconstruction; the actual original GUI source has signed scRGB or PQ.
    auto native_linear = target(side, side, scrgb);
    const std::vector<Half> native_pixels(side * side, half4(.5f,-.125f,1.f,1.f));
    upload(native_linear.Get(), native_pixels);
    auto native_pq = target(side, side, pq);
    backend::VideoFrameDx12 native{.queue = gpu.queue.Get(), .commands = gpu.list.Get(),
                                   .input = native_linear.Get(), .output = native_pq.Get()};
    Check(clean_pass.Record(native, {.mode = 6, .output = 1}) == S_OK, "native scRGB to PQ scene");
    auto pq_base = target(side, side, pq);
    native.output = pq_base.Get();
    gui_pixels[1] = half4(.25f,-.0625f,.5f,.5f);
    upload(captured_gui.Get(), gui_pixels);
    const HostGuiDomainDx12::Parameters signed_params{2, 0, 203.f, 1};
    Check(renderer.Prepare(native, native_pq.Get(), captured_gui.Get(), converted_gui.Get(), signed_params) == S_OK, "native signed UI domain");
    renderer.RecordPrepared(native, native_pq.Get(), captured_gui.Get(), converted_gui.Get(), signed_params);
    auto payload = read(converted_gui.Get(), Half{});
    Check(payload[1] == gui_pixels[1], "native signed scRGB GUI exact premultiplication");
    Check(read(pq_base.Get(), 0u)[0] == read(native_pq.Get(), 0u)[0], "native no-UI PQ code unchanged");
    clean_pass.RetireBuffers();
    auto back_linear = target(side, side, scrgb);
    native.input = native_pq.Get();
    native.output = back_linear.Get();
    Check(clean_pass.Record(native, {.mode = 5, .output = 2}) == S_OK, "native PQ to scRGB scene");
    auto sc_base = target(side, side, scrgb);
    native.output = sc_base.Get();
    const float pq_white = static_cast<float>(to_pq_code(203.0) / 1023.0);
    gui_pixels[1] = half4(pq_white * .5f,pq_white * .5f,pq_white * .5f,.5f);
    upload(captured_gui.Get(), gui_pixels);
    const HostGuiDomainDx12::Parameters pq_params{1, 0, 203.f, 2};
    Check(renderer.Prepare(native, back_linear.Get(), captured_gui.Get(), converted_gui.Get(), pq_params) == S_OK,
          "native PQ GUI source in absolute light");
    renderer.RecordPrepared(native, back_linear.Get(), captured_gui.Get(), converted_gui.Get(), pq_params);
    payload = read(converted_gui.Get(), Half{});
    const auto base = read(sc_base.Get(), Half{});
    const auto scene = read(back_linear.Get(), Half{});
    Check(std::abs(nits(payload[1]) - 101.5f) < .6f && base[0] == scene[0]
              && std::abs(nits(base[1]) - (nits(scene[1]) * .5f + nits(payload[1]))) < .2f,
          "native PQ GUI decoded, actual signed scRGB scene composited");
    std::cout << "PASS host GUI HDR absolute domain mode=1,2,3(mock),5,6 target=PQ,scRGB\n";
  }
  // BT.709/D65 sRGB UNORM8, 0..255 neutral ramp and primaries. Odd sizes
  // also exercise the two half-resolution tails and partial 8x8 workgroups.
  constexpr UINT width = 257, height = 65;
  constexpr size_t count = width * height;
  auto input = gpu.Texture(width, height);
  auto linear = target(width, height, scrgb);
  auto encoded = target(width, height, pq);
  std::vector<uint32_t> source(count);
  for (UINT i = 0; i < count; ++i) {
    source[i] = 0xaa000000u | std::min(255u, i % width) * 0x10101u;
  }
  source[width] = 0xff0000ffu;
  source[width + 1] = 0xff00ff00u;
  source[width + 2] = 0xffff0000u;
  upload(input.Get(), source);
  backend::VideoFrameDx12 frame{.queue = gpu.queue.Get(), .commands = gpu.list.Get(),
                                .input = input.Get(), .output = linear.Get()};
  const auto render = [&](PassSettings settings, ID3D12Resource* auxiliary = nullptr) {
    frame.output = linear.Get();
    settings.output = 2;
    Check(pass.Record(frame, settings, auxiliary) == S_OK, "scRGB recording");
    return read(linear.Get(), Half{});
  };
  const auto reference = render({});
  const auto boost = render({.mode = 1});
  Check(render({.mode = 1, .highlight_strength = 0.f}) == reference, "zero boost preserves reference");
  frame.output = encoded.Get();
  Check(pass.Record(frame, {.mode = 1}) == S_OK, "PQ recording");
  const auto codes = read(encoded.Get(), 0u);
  double error = 0.;
  for (UINT x = 0; x <= 255; ++x) {
    const double v = x / 255.;
    const double light = (v < 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
    const auto y = nits(boost[x]);
    // Typed FP16 render targets may truncate by one binary16 ULP.
    Check(std::abs(nits(reference[x]) - light * 203.) <= light * 203. / 1024. + .0001, "sRGB EOTF or paper white");
    Check(std::isfinite(y) && y >= 0 && y <= 1000.1f && (x == 0 || y > nits(boost[x - 1])), "ordered black-to-peak ramp");
    Check(x > 100 || std::abs(y - light * 203.) < 0.025, "shadow displacement");
    Check((codes[x] >> 30) == 2u && std::abs(XMConvertHalfToFloat(boost[x][3]) - 2.f / 3.f) < .001f, "source alpha");
    error = std::max(error, std::abs((codes[x] & 1023u) - to_pq_code(y)));
  }
  const bool black_agrees = !nits(boost[0]) && !(codes[0] & 0x3fffffffu);
  const bool peak_agrees = std::abs(nits(boost[255]) - 1000.f) < .7f;
  const bool diagnostics = GetEnvironmentVariableW(L"NR_NEXUS_HDR_RAMP_DIAGNOSTIC", nullptr, 0) != 0;
  if (diagnostics || !black_agrees || !peak_agrees || error >= 1.12) {
    // Diagnose neutral pixels against both encodings and an independent,
    // unquantized double-precision Boost calculation. The assertion is unchanged.
    std::cerr << std::setprecision(9) << "PQ agreement: black=" << black_agrees << " peak=" << peak_agrees
              << " peak_nits=" << nits(boost[255]) << " max_red_code_error=" << error << " limit=1.12\n";
    std::cerr << "x,sdr_code,ideal_nits,ref_half_r,boost_half_r,boost_half_g,boost_half_b,nits_r,nits_g,nits_b,"
                 "pq_r,pq_g,pq_b,pq_from_half_r,pq_from_ideal,dither_code,pq_ideal_dithered_round\n";
    for (UINT x = 0; x <= 255; ++x) {
      const double v = x / 255.;
      const double light = (v < 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
      const double start = 0.15;
      const double u = std::clamp((light - start) / (1.0 - start), 0.0, 1.0);
      const double ramp = std::min(u * 4.0, 1.0);
      const double onset = 1.0 / (1.0 + std::exp2((1.0 - 2.0 * ramp) / std::max(ramp * (1.0 - ramp), 1e-6)));
      const double ratio = (1.0 - start) / (1000.0 / 203.0 - start);
      const double denominator = std::max(1.0 - (1.0 - ratio) * u * onset, ratio);
      const double ideal = std::min(1000.0, (light + (1.0 - start) * u * (1.0 / denominator - 1.0)) * 203.0);
      const double hash = (x + 0.5) * 0.754877666 + 0.5 * 0.569840296;
      const double dither = (ideal > 0.0 ? hash - std::floor(hash) - 0.5 : 0.0);
      const double predicted = to_pq_code(ideal);
      const auto& p = boost[x];
      std::cerr << x << ',' << (source[x] & 255u) << ',' << ideal << ',' << reference[x][0]
                << ',' << p[0] << ',' << p[1] << ',' << p[2] << ',' << nits(p) << ',' << nits(p, 1) << ','
                << nits(p, 2) << ',' << (codes[x] & 1023u) << ',' << ((codes[x] >> 10) & 1023u) << ','
                << ((codes[x] >> 20) & 1023u) << ',' << to_pq_code(nits(p)) << ',' << predicted << ',' << dither
                << ',' << std::round(std::clamp(predicted + dither, 0.0, 1023.0)) << '\n';
    }
  }
  Check(black_agrees && peak_agrees && error < 1.12, "10-bit PQ and 80 nit scRGB agreement");
  for (UINT i = 0; i < 3; ++i) {
    Check(nits(boost[width + i], i) >= 202.8f && std::abs(nits(boost[width + i], (i + 1) % 3)) < 0.01f,
          "BT.709 primary hue");
  }
  const auto reduced = render({.mode = 1, .peak_nits = 600.f, .paper_white_nits = 180.f,
                               .saturation = 0.f, .contrast = 1.15f});
  Check(std::abs(nits(reduced[255]) - 600.f) < .4f && nits(reduced[48]) < nits(reference[48])
            && std::abs(nits(reduced[width]) - nits(reduced[width], 1)) < .05f, "peak, saturation and contrast");
  auto model = gpu.Texture(width, height, scrgb);
  std::vector<Half> model_pixels(count, Half{XMConvertFloatToHalf(5.f), XMConvertFloatToHalf(5.f), XMConvertFloatToHalf(5.f), 0u});
  model_pixels[0][1] = 0x7e00u;
  upload(model.Get(), model_pixels);
  const auto composite = render({.mode = 3}, model.Get());
  Check(composite[0] == reference[0] && std::abs(nits(composite[1]) - 400.f) < .35f && composite[1][3] == reference[1][3],
        "mock scRGB model, invalid pixel fallback and source alpha");
  // Neutral model toe, shadow release, model-recovered highlights and grade
  // endpoints must remain distinct. The mock isolates the production composite from NGX.
  for (UINT x = 0; x <= 32; ++x) {
    const auto dark = XMConvertFloatToHalf(std::pow(x / 255.f, 2.2f) * 203.f / 80.f);
    model_pixels[x] = {dark, dark, dark, 0u};
  }
  upload(model.Get(), model_pixels);
  const auto near_black = render({.mode = 3}, model.Get());
  for (UINT x = 1; x < 32; ++x) {
    Check(nits(near_black[x]) > nits(near_black[x - 1]), "ordered TrueHDR near-black ramp");
  }
  Check(std::abs(nits(near_black[5]) - nits(reference[5])) < .0006f
            && std::abs(nits(near_black[32]) - nits(model_pixels[32])) < .004f, "TrueHDR shadow and release");
  for (bool vary_contrast : {false, true}) {
    for (float amount : {0.f, .01f, .99f, 1.f, 1.01f, 1.99f, 2.f}) {
      PassSettings settings{.mode = 3};
      if (vary_contrast) settings.contrast = amount;
      else settings.saturation = amount;
      const auto graded = render(settings, model.Get());
      const float expected = std::lerp(nits(reference[5]), nits(model_pixels[5]), std::abs(amount - 1.f));
      Check(std::abs(nits(graded[5]) - expected) < .0006f, "continuous TrueHDR toe at neutral and grade endpoints");
    }
  }
  const auto pq_model = render({.mode = 4}, encoded.Get());
  Check(nits(pq_model[255]) > 988.f && nits(pq_model[255]) <= 1000.f, "mock PQ model decoding");
  frame.input = encoded.Get();
  const auto unpacked = render({.mode = 5});
  Check(std::abs(nits(unpacked[255]) - 1000.f) < 11.f, "native PQ transfer");
  frame.input = linear.Get();
  frame.output = encoded.Get();
  Check(pass.Record(frame, {.mode = 6}) == S_OK, "native scRGB transfer");
  const auto repacked = read(encoded.Get(), 0u);
  for (UINT x = 0; x <= 255; ++x) {
    Check((repacked[x] & 1023u) == (codes[x] & 1023u), "native PQ round trip");
  }
  std::vector<uint32_t> red_2020(count, (2u << 30) | 768u);
  upload(encoded.Get(), red_2020);
  frame.input = encoded.Get();
  const auto wide = render({.mode = 5});
  Check(nits(wide.front()) > 1000.f && nits(wide.front(), 1) < -100.f && nits(wide.front(), 2) < -10.f,
        "native BT.2020 red needs signed scRGB outside BT.709");
  frame.input = linear.Get();
  frame.output = model.Get();
  Check(pass.Record(frame, {.mode = 7}) == S_OK && read(model.Get(), Half{}) == wide,
        "native HDR passthrough preserves all channels exactly");
  frame.input = input.Get();
  frame.output = linear.Get();
  Check(FAILED(pass.Record(frame, {.mode = 3, .output = 2})) && FAILED(pass.Record(frame, {.mode = 1}))
            && FAILED(pass.Record(frame, {.mode = 4, .output = 2}, model.Get())), "invalid external input and output declaration");
  frame.slot = UINT_MAX;
  Check(FAILED(pass.Record(frame, {.mode = 1, .output = 2})), "invalid descriptor slot");
  frame.slot = 0;
  std::fill(source.begin(), source.end(), 0xff000000u);
  for (UINT y = 0; y < height; ++y) {
    source[y * width + 14] = 0xffffffffu;
    for (UINT x = 89; x < 96; ++x) {
      source[y * width + x] = 0xffebebebu;
    }
    for (UINT x = 128; x < width; ++x) {
      source[y * width + x] = 0xffffffffu;
    }
    if (y >= 28 && y < 37) {
      for (UINT x = 60; x < 69; ++x) {
        source[y * width + x] = 0xffffffffu;
      }
    }
  }
  upload(input.Get(), source);
  const auto hans = render({.mode = 2});
  const auto pattern_boost = render({.mode = 1});
  const auto half_hans = render({.mode = 2, .hans_strength = .5f});
  Check(render({.mode = 2, .hans_strength = 0.f}) == pattern_boost
            && render({.mode = 2, .hans_strength = 1.f}) == hans,
        "HAnS strength endpoints match unrestricted Boost and default local selection pixel for pixel");
  const auto protected_hans = render({.mode = 2, .hud_protection = 1.f});
  constexpr size_t stroke = width * 32 + 14, lamp = width * 32 + 64;
  Check(std::abs(nits(half_hans.back()) - .5f * (nits(pattern_boost.back()) + nits(hans.back()))) < 1.f
            && std::abs(nits(half_hans[lamp]) - .5f * (nits(pattern_boost[lamp]) + nits(hans[lamp]))) < 1.f,
        "HAnS strength interpolates the local brightness in linear light");
  Check(nits(hans[lamp]) > 930.f && std::abs(nits(hans.back()) - 366.7f) < 1.f, "HAnS local highlight selection");
  Check(nits(hans[stroke]) > 300.f && std::abs(nits(protected_hans[stroke]) - 203.f) < .16f
            && protected_hans.back() == hans.back(), "HUD stroke protection leaves broad whites alone");
  constexpr size_t bold = width * 32 + 92;
  const auto chart_reference = render({.mode = 0});
  Check(nits(hans[bold]) > nits(chart_reference[bold]) + 50.f
            && std::abs(nits(protected_hans[bold]) - nits(chart_reference[bold])) < .2f
            && protected_hans[lamp] == hans[lamp], "bold subtitle stays near reference white; isolated scene lamp stays HDR");
  Check(hans == render({.mode = 2}) && read(input.Get(), 0u) == source, "stable repeated HAnS and immutable source");
  Check(pass.ScratchBytes() >= uint64_t{(width + 1) / 2} * ((height + 1) / 2) * 16, "two HAnS half-resolution surfaces");
  std::cout << "ramp_levels=256 peak_nits=" << nits(boost[255]) << " max_pq_code_error=" << error
            << " hans_broad_0_50_100_nits=" << nits(pattern_boost.back()) << '/' << nits(half_hans.back()) << '/' << nits(hans.back())
            << " hans_lamp_nits=" << nits(hans[lamp]) << " hans_broad_nits=" << nits(hans.back())
            << " hud_before_nits=" << nits(hans[stroke]) << " hud_after_nits=" << nits(protected_hans[stroke]) << '\n';

  auto bgr = gpu.Texture(1, 1, DXGI_FORMAT_B8G8R8A8_UNORM);
  auto second = gpu.Texture(1, 1, DXGI_FORMAT_B8G8R8A8_UNORM);
  auto packed = target(1, 1, rgba);
  auto tiny = target(1, 1, scrgb);
  frame.input = bgr.Get();
  frame.output = tiny.Get();
  Check(FAILED(pass.Record(frame, {.mode = 2, .output = 2})), "resize requires retiring scratch first");
  pass.RetireBuffers();
  Check(!pass.ScratchBytes(), "scratch retired");
  upload(bgr.Get(), std::array{0xffffffffu});
  upload(second.Get(), std::array{0xff804020u});
  Check(pass.Record(frame, {.mode = 2, .output = 2}) == S_OK, "single-pixel HAnS");
  frame.input = second.Get();
  frame.output = packed.Get();
  frame.slot = 1;
  Check(pass.Record(frame, {.mode = 7}) == S_OK && read(packed.Get(), 0u)[0] == 0xff204080u,
        "second slot preserves unmodified SDR for NGX");
  Check(std::abs(nits(read(tiny.Get(), Half{})[0]) - 366.7f) < 1.f, "first slot remains valid");
  pass.RetireBuffers();
  if (benchmark) {
    constexpr UINT batches = 10, repeats = 8;
    const UINT w = (replay ? std::stoul(argv[4]) : 3840);
    const UINT h = (replay ? std::stoul(argv[5]) : 2160);
    Check(w && h && w <= 8192 && h <= 8192, "benchmark dimensions");
    auto color = gpu.Texture(w, h);
    auto display = target(w, h, pq);
    std::vector<uint32_t> chart(w * h);
    const size_t bytes = chart.size() * sizeof(uint32_t);
    std::ifstream stream;
    size_t frames = 0;
    if (replay) {
      const std::filesystem::path path(argv[3]);
      const auto size = std::filesystem::file_size(path);
      Check(size && size % bytes == 0, "RGBA8 sequence extent");
      frames = size / bytes;
      stream.open(path, std::ios::binary);
      Check(stream.good(), "open RGBA8 sequence");
    } else {
      for (UINT y = 0; y < h; ++y) {
        for (UINT x = 0; x < w; ++x) {
          const auto value = (y % 128 < 4 ? 255u : x * 255 / (w - 1));
          chart[y * w + x] = 0xff000000u | value * 0x10101u;
        }
      }
      upload(color.Get(), chart);
    }
    const auto load = [&](size_t index) {
      stream.seekg(index * bytes);
      stream.read(reinterpret_cast<char*>(chart.data()), bytes);
      Check(stream.good(), "read RGBA8 frame");
      upload(color.Get(), chart);
    };
    frame.input = color.Get();
    frame.output = display.Get();
#if defined(NR_NEXUS_TEST_HDR_TRUEHDR)
    constexpr UINT variants = 4;
    namespace nr = renodx::addons::dlss5;
    namespace dlss = nr::native_dlaa;
    using Clock = std::chrono::steady_clock;
    // The production feature retires asynchronously. Let the shared session
    // finish before unloading the test process, including on assertion failure.
    struct Session {
      const void* identity;
      std::optional<nr::hdr::truehdr::StreamDx12> stream{std::in_place};

      bool Close() {
        stream.reset();
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        do {
          auto next = dlss::SessionDx12::ForDevice(identity);
          if (next && !next->Started()) return true;
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } while (Clock::now() < deadline);
        return false;
      }

      ~Session() {
        if (stream) Close();
      }
    } session{.identity = backend::client::NATIVE_DEVICE_IDENTITY(gpu.device.Get())};
    const auto directory = std::filesystem::current_path();
    const auto deadline = Clock::now() + std::chrono::seconds(60);
    auto status = session.stream->Prepare(gpu.device.Get(), directory);
    while (status.result == dlss::Result::BUSY && Clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      status = session.stream->Prepare(gpu.device.Get(), directory);
    }
    Check(status.result == dlss::Result::READY, status.reason ? status.reason : "TrueHDR preparation");
    const auto module = GetModuleHandleW((directory / L"NR-Nexus" / L"nvngx_truehdr.dll").c_str());
    const auto version = nr::sr::ResolveTrueHdrRuntime(session.stream->Identity(), module);
    Check(module && version.evidence == nr::sr::RuntimeEvidence::FEATURE_IMAGE, "TrueHDR DLL mismatch");
    ComPtr<ID3D12Resource> neural;
    Check(SUCCEEDED(backend::AllocateVideoColor(gpu.device.Get(), {w, h}, scrgb, &neural,
                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)), "TrueHDR model target");
    const auto desc = neural->GetDesc();
    std::cout << "TrueHDR feature=14 version=" << version.major << '.' << version.minor << '.' << version.patch
              << " FP16_target_bytes=" << gpu.device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes << '\n';
    size_t evaluations = 0;
#else
    constexpr UINT variants = 3;
#endif
    const auto convert = [&](UINT mode, UINT encoding) {
      ID3D12Resource* auxiliary = nullptr;
#if defined(NR_NEXUS_TEST_HDR_TRUEHDR)
      if (mode == 3) {
        constexpr auto sdk = nr::hdr::truehdr::Settings::FromPaperWhite(100, 100, 203, 1000);
        auxiliary = neural.Get();
        const auto result = session.stream->Record(gpu.list.Get(), color.Get(), auxiliary, sdk);
        Check(result.result == dlss::Result::READY, result.reason ? result.reason : "TrueHDR evaluation");
        ++evaluations;
      }
#endif
      Check(pass.Record(frame, {.mode = mode, .output = encoding, .hud_protection = .5f}, auxiliary) == S_OK,
            "final composition");
    };
    auto times = d3d12_test::CreateTimestampQueries(gpu, variants * repeats);
    std::array<std::vector<double>, variants> samples;
    for (UINT batch = 0; batch <= batches; ++batch) {
      if (replay) load((frames - 1) * batch / batches);
      for (UINT i = 0; i < variants * repeats; ++i) {
        frame.slot = i;
        times.Begin(gpu.list.Get(), i);
        convert(i % variants, 1);
        gpu.list->EndQuery(times.heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * i + 1);
      }
      // Resolve once per batch to keep GPU work contiguous between passes.
      gpu.list->ResolveQueryData(times.heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2 * times.interval_count,
                                 times.readback.Get(), 0);
      gpu.Submit();
      if (!batch) continue;
      const auto resolved = times.ReadAll();
      for (UINT i = 0; i < variants * repeats; ++i) {
        Check(resolved[i].ticks > 0, "ordered timestamps");
        samples[i % variants].push_back(resolved[i].gpu_ms);
      }
    }
    std::cout << "D3D12 " << w << 'x' << h << (replay ? " SDR capture" : " SDR gray ramp + white strokes")
              << " -> HDR10; per-pass GPU timestamps, HUD 0.5, "
              << "8 warmup, 80 measured per mode, scratch_bytes=" << pass.ScratchBytes() << '\n';
    for (UINT i = 0; i < variants; ++i) {
      auto& values = samples[i];
      std::sort(values.begin(), values.end());
      const auto mid = values.size() / 2;
      std::cout << "mode=" << i << " gpu_ms_median=" << (values[mid - 1] + values[mid]) * .5
                << " gpu_ms_p95=" << values[values.size() * 95 / 100 - 1] << '\n';
    }
    if (replay) {
      // Analyze the same source in scRGB before PQ quantization. Report
      // display-referred Y independently of the brightest RGB component.
      auto output = target(w, h, scrgb);
      frame.output = output.Get();
      std::vector<float> lookup(65536);
      for (UINT i = 0; i < lookup.size(); ++i) {
        lookup[i] = XMConvertHalfToFloat(static_cast<uint16_t>(i)) * 80.f;
      }
      std::ofstream csv("replay.csv");
      csv << "frame,mode,mean_nits,peak_y_nits,peak_rgb_nits,p999_nits,above_paper_white,sha256_scrgb\n";
      for (size_t index = 0; index < frames; ++index) {
        load(index);
        for (UINT mode = 0; mode < variants; ++mode) {
          convert(mode, 2);
          auto pixels = read(output.Get(), Half{});
          std::array<UINT, 10002> histogram{};
          float high = 0.f, maximum = 0.f;
          double sum = 0.;
          size_t above = 0;
          for (const auto& pixel : pixels) {
            const float r = lookup[pixel[0]], g = lookup[pixel[1]], b = lookup[pixel[2]];
            const float y = r * .212639f + g * .715169f + b * .072192f;
            Check(std::isfinite(y) && y >= -.01f && y <= 1000.1f, "finite replay luminance");
            ++histogram[static_cast<UINT>(std::max(y, 0.f) * 10.f)];
            sum += y;
            high = std::max(high, y);
            maximum = std::max({maximum, r, g, b});
            if (y > 203.01f) ++above;
          }
          UINT p999 = 0;
          const auto threshold = (pixels.size() * 999 + 999) / 1000;
          for (size_t n = histogram.front(); n < threshold;) {
            n += histogram[++p999];
          }
          std::array<UCHAR, 32> hash{};
          Check(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(pixels.data()),
                           static_cast<ULONG>(pixels.size() * sizeof(Half)), hash.data(), static_cast<ULONG>(hash.size())) == 0,
                "scRGB frame hash");
          csv << index << ',' << mode << ',' << std::setprecision(9) << sum / pixels.size() << ',' << high << ','
              << maximum << ',' << p999 * .1 << ',' << static_cast<double>(above) / pixels.size() << ',';
          for (const auto byte : hash) {
            csv << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(byte);
          }
          csv << std::dec << '\n';
        }
      }
      csv.close();
      Check(csv.good(), "write replay metrics");
      std::cout << "SDR input frames=" << frames << " modes=reference,Boost,HAnS"
                << (variants == 4 ? ",TrueHDR" : "") << " -> scRGB; see replay.csv\n";
    }
#if defined(NR_NEXUS_TEST_HDR_TRUEHDR)
    Check(evaluations == (batches + 1) * repeats + frames && session.Close(), "TrueHDR count or session retirement");
    std::cout << "TrueHDR completed_evaluations=" << evaluations << " fence=" << gpu.serial << '\n';
    evidence = "NATIVE_GPU + NATIVE_NGX";
#endif
  }
  if (messages) {
    for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
      SIZE_T size = 0;
      messages->GetMessage(i, nullptr, &size);
      std::vector<uint8_t> bytes(size);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
      Check(SUCCEEDED(messages->GetMessage(i, message, &size)), "read debug message");
      if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
        std::cerr << message->pDescription << '\n';
        Check(message->Severity > D3D12_MESSAGE_SEVERITY_ERROR, "D3D12 validation error");
      }
    }
  }
  std::cout << "PASS " << evidence << ", D3D12 debug="
            << bool(messages) << " submissions=" << gpu.serial << '\n';
  return 0;
} catch (const std::exception& error) {
  std::cerr << "FAIL " << error.what() << '\n';
  return 1;
}
