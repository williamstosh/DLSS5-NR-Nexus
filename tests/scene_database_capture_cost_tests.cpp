/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// The comparison uses a separate Luma-licensed extract. See
// scene_database_capture_cost_luma.hpp and database/sources/luma-license.md.
#include <d3d11_1.h>
#include <DirectXPackedVector.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "dx11_scene_test_gpu.hpp"
#include "scene_database_capture_cost_luma.hpp"
#include "scene_ue4_fixture.hpp"
#include "temporal/scene_feed_dx11.hpp"

namespace capture_cost {

using Microsoft::WRL::ComPtr;
namespace dx11 = renodx::addons::dlss5::scene_feed::dx11;
namespace ue4 = dx11::ue4;
namespace fs = std::filesystem;
using nlohmann::json;

constexpr UINT WIDTH = 3840, HEIGHT = 2160;
using Targets = std::array<ID3D11Resource*, 4>;

void Check(bool valid, const char* message) {
  if (!valid) throw std::runtime_error(message);
}

int64_t Now() {
  LARGE_INTEGER time{};
  Check(QueryPerformanceCounter(&time) != FALSE, "QueryPerformanceCounter");
  return time.QuadPart;
}

double Microseconds() {
  LARGE_INTEGER frequency{};
  Check(QueryPerformanceFrequency(&frequency) != FALSE, "QueryPerformanceFrequency");
  return 1.e6 / static_cast<double>(frequency.QuadPart);
}

void Report(const char* name, std::vector<double> samples, size_t batch = 1) {
  std::sort(samples.begin(), samples.end());
  std::printf("%s samples=%zu per_sample=%zu p50_us=%.4f p95_us=%.4f\n",
              name, samples.size(), batch, samples[(samples.size() - 1) / 2],
              samples[(samples.size() * 95 + 99) / 100 - 1]);
}

// A saved crop carries its absolute position. Leave all other pixels at
// fixture defaults; translating it to (0,0) changes camera reprojection.
struct Replay {
  std::array<std::byte, 4096> globals{};
  std::array<std::byte, 8192> view{};
  D3D11_BOX crop{};
  std::vector<uint64_t> depth;
  std::vector<std::byte> color, motion, history, expected_motion, expected_coverage;
  UINT Width() const { return crop.right - crop.left; }
  UINT Height() const { return crop.bottom - crop.top; }

  void Load(const fs::path& manifest) {
    std::ifstream stream(manifest);
    const auto frame = json::parse(stream);
    Check(frame.at("api") == "d3d11" && frame.at("stage") == "cs" && frame.at("bindings_complete") == true
          && frame.at("shader") == "0x3DE48FAE" && frame.at("shader_bytes") == ue4::SHADER_BYTES
          && frame.at("threads") == json::array({8, 8, 1}) && frame.at("groups") == json::array({480, 270, 1})
          && frame.at("outputs").size() == 1,
          "expected native Stray 4K TAA dispatch");
    const auto& output = frame.at("outputs").at(0);
    Check(output.at("slot") == 0 && output.at("format") == DXGI_FORMAT_R16G16B16A16_FLOAT
          && output.at("width") == WIDTH && output.at("height") == HEIGHT, "expected native u0");
    const auto& decoded = frame.at("decoded");
    Check(decoded.at("width") == WIDTH && decoded.at("height") == HEIGHT
          && decoded.at("game_reset") == false && decoded.at("camera_known") == false,
          "expected GPU-view guides without camera cut");
    const auto& plane = decoded.at("coverage_plane");
    const UINT x = plane.at("x"), y = plane.at("y"), w = plane.at("width"), h = plane.at("height");
    Check(x < WIDTH && y < HEIGHT && w && h && w <= WIDTH - x && h <= HEIGHT - y, "invalid crop");
    crop = {x, y, 0, x + w, y + h, 1};
    const auto read = [&](const json& entry, const std::string& suffix, auto& bytes) {
      // Resolve only a sibling of the supplied manifest, never a path from JSON.
      auto file = manifest;
      file.replace_extension();
      file += "-" + suffix + ".bin";
      Check(entry.at("file") == file.filename().string() && fs::file_size(file) == bytes.size(), "file or size mismatch");
      std::ifstream input(file, std::ios::binary);
      Check(!!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())),
            "short plane read");
    };
    const auto image = [&](const json& entry, const std::string& suffix, UINT format, size_t stride) {
      Check(entry.at("x") == x && entry.at("y") == y && entry.at("width") == w && entry.at("height") == h
            && entry.at("row_pitch") == w * stride && entry.at("format") == format, "incompatible plane");
      std::vector<std::byte> bytes(w * h * stride);
      read(entry, suffix, bytes);
      return bytes;
    };
    const auto find = [&](const char* array, UINT slot) -> const json& {
      for (const auto& item : frame.at(array)) {
        if (item.at("slot") == slot) return item;
      }
      throw std::runtime_error("missing binding");
    };
    const auto texture = [&](UINT slot, UINT format, size_t stride) {
      const auto& entry = find("candidates", slot);
      Check(entry.at("source_width") == WIDTH && entry.at("source_height") == HEIGHT
            && entry.at("frame") == frame.at("frame") && entry.at("shader") == frame.at("shader"), "source mismatch");
      return image(entry, "t" + std::to_string(slot), format, stride);
    };
    color = texture(1, DXGI_FORMAT_R11G11B10_FLOAT, 4);
    const auto z = texture(2, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, 8);
    depth.assign(WIDTH * HEIGHT, std::bit_cast<uint32_t>(.25f));
    for (UINT row = 0; row < h; ++row) {
      std::memcpy(&depth[(y + row) * WIDTH + x], z.data() + row * w * 8, w * 8);
    }
    motion = texture(3, DXGI_FORMAT_R16G16B16A16_UNORM, 8);
    history = texture(5, DXGI_FORMAT_R16G16B16A16_FLOAT, 8);
    for (UINT slot : {0u, 1u}) {
      const auto& entry = find("constant_buffers", slot);
      Check(entry.at("offset") == 0 && entry.at("size") == (slot ? view.size() : globals.size()), "CB range");
      if (slot) read(entry, "b1", view);
      else read(entry, "b0", globals);
    }
    expected_motion = image(decoded.at("motion_plane"), "motion", DXGI_FORMAT_R16G16_FLOAT, 4);
    expected_coverage = image(plane, "coverage", DXGI_FORMAT_R8_UINT, 1);
  }

  void Setup(ue4::test::Fixture& fixture, ID3D11Device* device, ID3D11DeviceContext* context) {
    Check(fixture.Setup(context, WIDTH, HEIGHT, depth), "create native-layout fixture");
    auto& resources = fixture.resources;
    if (depth.empty()) {
      std::copy(resources.globals.begin(), resources.globals.end(), globals.begin());
      std::copy(resources.view.begin(), resources.view.end(), view.begin());
    } else {
      context->UpdateSubresource(resources.inputs[1].Get(), 0, &crop, color.data(), Width() * 4, 0);
      context->UpdateSubresource(resources.inputs[3].Get(), 0, &crop, motion.data(), Width() * 8, 0);
      context->UpdateSubresource(resources.inputs[5].Get(), 0, &crop, history.data(), Width() * 8, 0);
      std::copy_n(globals.begin(), resources.globals.size(), resources.globals.begin());
      std::copy_n(view.begin(), resources.view.size(), resources.view.begin());
    }
    // The fixture's default buffers contain only the used registers. Replay
    // the real pool allocations, with CPU visibility of b0 and GPU-only b1.
    const auto create = [&](const auto& bytes, ComPtr<ID3D11Buffer>& buffer) {
      D3D11_BUFFER_DESC desc{.ByteWidth = static_cast<UINT>(bytes.size()), .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      D3D11_SUBRESOURCE_DATA data{.pSysMem = bytes.data()};
      Check(SUCCEEDED(device->CreateBuffer(&desc, &data, buffer.ReleaseAndGetAddressOf())), "create pool CB");
    };
    create(globals, fixture.globals);
    create(view, fixture.view);
    ID3D11Buffer* buffers[]{fixture.globals.Get(), fixture.view.Get()};
    context->CSSetConstantBuffers(0, 2, buffers);
    fixture.UseGpuView();
    resources.view_bytes = resources.view_size = static_cast<UINT>(view.size());
    std::printf("layout=Stray_DX11_0x3DE48FAE shader=fixture size=%ux%u b0=%zu b1=%zu input=%s crop=%u,%u,%ux%u\n",
                WIDTH, HEIGHT, globals.size(), view.size(), depth.empty() ? "synthetic" : "capture_with_synthetic_border",
                crop.left, crop.top, Width(), Height());
  }
};

// Compare only resolution of the four shared identities. This uses the
// production ViewReader on the known slots of a reflected CS, without the
// discovery graph's view cache. Time the full Observe call independently.
bool ReadNexus(ID3D11DeviceContext* context, const dx11::Frame& frame, const Targets& expected) {
  dx11::discovery::ViewReader reader;
  std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> outputs{};
  context->CSGetUnorderedAccessViews(0, static_cast<UINT>(outputs.size()), outputs.data());
  std::array<ComPtr<ID3D11Texture2D>, 4> textures;
  dx11::Surface surface;
  bool valid = true;
  for (UINT i = 0; i < outputs.size(); ++i) {
    ComPtr<ID3D11UnorderedAccessView> view;
    view.Attach(outputs[i]);
    if (!i && view) {
      valid &= reader.Read<D3D11_UNORDERED_ACCESS_VIEW_DESC>(view.Get(), D3D11_UAV_DIMENSION_TEXTURE2D, frame, i,
                                                            &surface, &textures[3]);
    }
  }
  std::array<ID3D11ShaderResourceView*, 6> inputs{};
  context->CSGetShaderResources(0, static_cast<UINT>(inputs.size()), inputs.data());
  for (UINT i = 0; i < inputs.size(); ++i) {
    ComPtr<ID3D11ShaderResourceView> view;
    view.Attach(inputs[i]);
    if (i >= 1 && i <= 3 && view) {
      valid &= reader.Read<D3D11_SHADER_RESOURCE_VIEW_DESC>(view.Get(), D3D11_SRV_DIMENSION_TEXTURE2D, frame, i,
                                                           &surface, &textures[i - 1]);
    }
  }
  return valid && Targets{textures[0].Get(), textures[1].Get(), textures[2].Get(), textures[3].Get()} == expected;
}

void MeasureReads(ue4::test::Fixture& fixture, ID3D11Device* device, const Replay& replay) {
  auto* context = fixture.context.Get();
  const auto& resources = fixture.resources;
  const Targets expected{resources.inputs[1].Get(), resources.inputs[2].Get(),
                         resources.inputs[3].Get(), resources.outputs[0].Get()};
  const auto locate = [&] { return luma::Locate(context, WIDTH, HEIGHT); };
  const auto slots = locate();
  Check(slots == luma::Slots{1, 2, 3}, "Luma SRV candidate mismatch");
  const auto luma_read = [&] { return luma::Read(context, slots, WIDTH, HEIGHT, expected); };
  const auto nexus_read = [&] { return ReadNexus(context, fixture.pass.frame, expected); };
  Check(luma_read() && nexus_read(), "different resource identities");
  // Both comparisons must notice a changed binding, including after a
  // previous success. The fixture retains all views across this test.
  ID3D11ShaderResourceView* missing = nullptr;
  context->CSSetShaderResources(3, 1, &missing);
  Check(locate() == luma::Slots{} && !luma_read() && !nexus_read(), "stale velocity binding");
  context->CSSetShaderResources(3, 1, fixture.srvs[3].GetAddressOf());

  static Targets observed;
  static bool valid = false;
  dx11::SetObserver(+[](ID3D11DeviceContext*, const dx11::Pass& pass, const dx11::Resources& bound) noexcept {
    observed = {bound.inputs[1].Get(), bound.inputs[2].Get(), bound.inputs[3].Get(), bound.outputs[0].Get()};
    valid = ue4::Matches(pass) && bound.globals_valid && bound.view_bound && !bound.view_valid;
    return false;
  }, ue4::SHADER_CRC32, ue4::TAAU_SHADER_CRC32, true);
  const auto observe = [&] {
    valid = false;
    dx11::internal::Observe(context, true, fixture.pass.groups);
    return valid && observed == expected;
  };
  dx11::OnPresent(context, 0, WIDTH, HEIGHT, true, 1);
  observe();  // Learn the constant ranges before the next CPU write.
  dx11::OnPresent(context, 1, WIDTH, HEIGHT, true, 1);
  dx11::internal::constants.Write(reinterpret_cast<uintptr_t>(device), reinterpret_cast<uintptr_t>(fixture.globals.Get()),
                                  replay.globals.size(), 0, UINT64_MAX, replay.globals.data());
  Check(observe(), "production observer did not receive known pass and constants");

  constexpr size_t BATCH = 128;
  const auto us = Microseconds();
  const auto run = [&](auto&& read) {
    const auto start = Now();
    for (size_t i = 0; i < BATCH; ++i) Check(read(), "capture changed during measurement");
    return static_cast<double>(Now() - start) * us / BATCH;
  };
  std::vector<double> luma_samples, nexus_samples, signatures, full;
  for (int i = 0; i < 32; ++i) {
    if (i % 2 == 0) luma_samples.push_back(run(luma_read));
    nexus_samples.push_back(run(nexus_read));
    if (i % 2 != 0) luma_samples.push_back(run(luma_read));
    signatures.push_back(run([&] { return locate() == slots; }));
    full.push_back(run(observe));
  }
  dx11::SetObserver(nullptr);
  dx11::Reset(context);
  Report("cpu.shared.luma_cs_resources", std::move(luma_samples), BATCH);
  Report("cpu.shared.nexus_view_reader_subset", std::move(nexus_samples), BATCH);
  Report("cpu.separate.luma_repeat_initial_srv_scan", std::move(signatures), BATCH);
  Report("cpu.separate.nexus_observe_known_pass", std::move(full), BATCH);
}

void CheckCrop(const Replay& replay, ID3D11Device* device, ID3D11DeviceContext* context, const ue4::Fields& fields) {
  if (replay.expected_coverage.empty()) return;
  const auto read = [&](ID3D11Texture2D* texture, UINT stride) {
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);
    desc.Width = replay.Width();
    desc.Height = replay.Height();
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "staging crop");
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, 0, &replay.crop);
    const size_t row = desc.Width * stride;
    std::vector<std::byte> bytes(row * desc.Height);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "map crop");
    for (UINT i = 0; i < desc.Height; ++i) {
      std::memcpy(bytes.data() + i * row, static_cast<const std::byte*>(mapped.pData) + i * mapped.RowPitch, row);
    }
    context->Unmap(staging.Get(), 0);
    return bytes;
  };
  const auto coverage = read(fields.coverage.Get(), 1);
  const auto motion = read(fields.motion.Get(), 4);
  const auto depth = read(fields.depth.Get(), 4);
  size_t mask_errors = 0, depth_errors = 0;
  std::array<size_t, 3> differences{};
  int max_ulp = 0;
  float max_diff = 0;
  for (size_t i = 0; i < coverage.size(); ++i) {
    const auto source = std::to_integer<unsigned>(replay.expected_coverage[i]);
    Check(source < differences.size(), "invalid reference coverage");
    mask_errors += coverage[i] != replay.expected_coverage[i];
    const auto pixel = (replay.crop.top + i / replay.Width()) * WIDTH + replay.crop.left + i % replay.Width();
    const float z = std::bit_cast<float>(static_cast<uint32_t>(replay.depth[pixel]));
    const float expected = z >= 0.f && z <= 1.f ? z : 0.f;
    depth_errors += std::memcmp(&expected, depth.data() + i * 4, 4) != 0;
    for (UINT axis = 0; axis < 2; ++axis) {
      const auto component = [&](const auto& data) {
        uint16_t bits;
        std::memcpy(&bits, data.data() + i * 4 + axis * 2, 2);
        return bits;
      };
      const auto actual = component(motion);
      const auto reference = component(replay.expected_motion);
      const auto value = [](uint16_t half) { return DirectX::PackedVector::XMConvertHalfToFloat(half); };
      const float error = std::abs(value(actual) - value(reference)) * (axis ? HEIGHT : WIDTH);
      Check(std::isfinite(error), "nonfinite motion");
      // Preserve numeric order across negative values and coalesce signed zeros.
      const auto rank = [](uint16_t half) { return (half & 0x8000) ? -(half & 0x7fff) : static_cast<int>(half); };
      max_ulp = std::max(max_ulp, std::abs(rank(actual) - rank(reference)));
      differences[source] += error != 0.f;
      max_diff = std::max(max_diff, error);
    }
  }
  std::printf("crop pixels=%zu coverage_errors=%zu depth_errors=%zu different_empty=%zu different_camera=%zu "
              "different_object=%zu max_half_ulp=%d max_motion_px=%.7f\n",
              coverage.size(), mask_errors, depth_errors, differences[0], differences[1], differences[2], max_ulp, max_diff);
  Check(!mask_errors && !depth_errors, "coverage or depth changed");
}

// QPC measures submission, never GPU completion. Query readback, validation,
// uploads, shader compilation and target allocation are outside timed windows.
void MeasureDecode(ue4::test::Fixture& fixture, ID3D11Device* device, const Replay& replay, bool hardware) {
  auto* context = fixture.context.Get();
  ue4::Decoder decoder;
  ue4::Fields fields;
  const auto decode = [&] {
    Check(decoder.Decode(context, fixture.pass, fixture.resources, &fields), "production UE4 guide decode");
    Check(fields.motion && fields.depth && fields.coverage && !fields.color && !fields.camera_known, "guide outputs");
  };
  decode();
  CheckCrop(replay, device, context, fields);
  const size_t count = hardware ? 48 : 4;
  const auto create = [&](D3D11_QUERY type) {
    const D3D11_QUERY_DESC desc{.Query = type};
    ComPtr<ID3D11Query> query;
    Check(SUCCEEDED(device->CreateQuery(&desc, &query)), "DX11 timestamp query unavailable");
    return query;
  };
  auto disjoint = create(D3D11_QUERY_TIMESTAMP_DISJOINT);
  std::vector<ComPtr<ID3D11Query>> stamps;
  for (size_t i = 0; i < count * 2; ++i) stamps.push_back(create(D3D11_QUERY_TIMESTAMP));
  std::vector<double> submit(count), elapsed(count);
  const auto us = Microseconds();
  context->Begin(disjoint.Get());
  for (size_t i = 0; i < count; ++i) {
    context->End(stamps[2 * i].Get());
    const auto start = Now();
    decode();
    submit[i] = static_cast<double>(Now() - start) * us;
    context->End(stamps[2 * i + 1].Get());
  }
  context->End(disjoint.Get());
  context->Flush();
  const auto deadline = GetTickCount64() + 15000;
  const auto read = [&](ID3D11Query* query, auto& data) {
    while (true) {
      const auto hr = context->GetData(query, &data, sizeof(data), D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (hr == S_OK) return;
      Check(hr == S_FALSE && GetTickCount64() < deadline, "DX11 timestamp read failed or timed out");
      Sleep(1);
    }
  };
  D3D11_QUERY_DATA_TIMESTAMP_DISJOINT calibration{};
  read(disjoint.Get(), calibration);
  Check(!calibration.Disjoint && calibration.Frequency, "disjoint timestamps; no GPU result");
  for (size_t i = 0; i < count; ++i) {
    UINT64 begin = 0, end = 0;
    read(stamps[2 * i].Get(), begin);
    read(stamps[2 * i + 1].Get(), end);
    Check(end > begin, "invalid timestamp interval");
    elapsed[i] = static_cast<double>(end - begin) * 1.e6 / static_cast<double>(calibration.Frequency);
  }
  Report("cpu.separate.nexus_guides_submit", std::move(submit));
  Report(hardware ? "gpu.separate.nexus_guides" : "warp.separate.nexus_guides", std::move(elapsed));
}

int Run(int argc, char** argv) {
  Replay replay;
  if (argc >= 3 && std::string_view(argv[1]) == "--capture") {
    replay.Load(argv[2]);
    argc -= 2;
    argv += 2;
  }
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  const bool hardware = dx11_scene_test::CreateDevice(argc, argv, 0, &device, &context);
  ue4::test::Fixture fixture;
  replay.Setup(fixture, device.Get(), context.Get());
  MeasureReads(fixture, device.Get(), replay);
  MeasureDecode(fixture, device.Get(), replay, hardware);
  std::printf("PASS %s DX11 capture cost, native 4K layout\n", hardware ? "NATIVE_GPU" : "WARP");
  return 0;
}

}  // namespace capture_cost

int main(int argc, char** argv) {
  try {
    return capture_cost::Run(argc, argv);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL DX11 capture cost: %s\n", error.what());
    return 1;
  }
}
