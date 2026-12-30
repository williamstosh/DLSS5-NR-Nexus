/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

#include "../temporal/scene_constants_dx11.hpp"
#include "../temporal/scene_feed_dx11.hpp"
#include "scene_ue4_fixture.hpp"

namespace {
using namespace renodx::addons::dlss5::scene_feed::dx11;

void Check(bool ok, const char* reason) {
  if (!ok) throw std::runtime_error(reason);
}

static Pass seen;
static uint32_t calls = 0;
static bool intercept = false;
static bool saw_constants = false;

bool ObservePass(ID3D11DeviceContext* context, const Pass& pass, const Resources& resources) noexcept {
  ++calls;
  seen = pass;
  saw_constants = resources.constants_valid;
  if (internal::Observe(context, pass.compute, pass.groups)) std::terminate();
  return intercept && resources.inputs[0] != nullptr && resources.outputs[0] != nullptr;
}

void CheckProgramTaa(ID3D11Device* device, ID3D11DeviceContext* context) {
  namespace db = renodx::addons::dlss5::scene_feed::database;
  SetObserver(+[](ID3D11DeviceContext* context, const Pass& pass, const Resources& resources) noexcept {
    seen = pass;
    ue4::Decoder decoder;
    ue4::Fields fields;
    saw_constants = decoder.Decode(context, pass, resources, &fields)
        && !fields.layout && !fields.camera_known && fields.depth && fields.motion && fields.coverage;
#if defined(NR_NEXUS_DEV_CONTROL)
    saw_constants &= fields.rules.object_input && fields.rules.motion.layout == 71 && fields.rules.depth.layout == 71
                     && fields.rules.motion.direct && fields.rules.depth.direct;
    fields.DropMotion();
    saw_constants &= !fields.rules.object_input && !fields.rules.motion.layout && fields.rules.depth.layout == 71;
#endif
    return false;
  }, ue4::SHADER_CRC32, ue4::TAAU_SHADER_CRC32, true);
  for (const bool stencil : {false, true}) {
    ue4::test::Fixture fixture;
    Check(fixture.SetupEngine(context, stencil, stencil), "unlisted UE4 program fixture");
    const auto& pass = fixture.pass;
    const auto publish = [&](db::State state, DXGI_FORMAT motion, DXGI_FORMAT color = DXGI_FORMAT_UNKNOWN) {
      auto catalog = std::make_shared<db::program::Index>();
      auto& program = catalog->Add(db::Api::DX11, true, db::program::Hash::FNV32, pass.shader.taa_fnv32);
      program.pass = stencil ? "taau" : "taa";
      const auto bind = [&](db::Field field, uint32_t slot, DXGI_FORMAT format, const char* value) {
        program.Get(field) = {.state = state, .slot = slot, .format = uint32_t(format),
                              .method = field == db::Field::PASS ? "shader.output" : "shader.srv",
                              .value = value, .words = {slot}, .count = 1, .source = db::Source::SHARED, .layout = 71};
      };
      bind(db::Field::COLOR, 1, color == DXGI_FORMAT_UNKNOWN ? pass.inputs[1].format : color, "srv");
      bind(db::Field::DEPTH, 2, pass.inputs[2].format, "srv");
      if (motion != DXGI_FORMAT_UNKNOWN) bind(db::Field::MOTION, 3, motion, "srv.xy.ue4");
      bind(db::Field::HISTORY, pass.input_count - 1, pass.inputs[pass.input_count - 1].format, "srv");
      bind(db::Field::PASS, 0, pass.outputs[0].format, "uav");
      db::program::Publish(std::move(catalog));
    };
    const auto observe = [&] {
      const auto& frame = pass.frame;
      OnPresent(context, frame.sequence, frame.width, frame.height, true, frame.epoch);
      Check(fixture.Advance(), "advance declared history");
      const auto& globals = fixture.resources.globals;
      internal::constants.Write(reinterpret_cast<uintptr_t>(device), reinterpret_cast<uintptr_t>(fixture.globals.Get()),
                                sizeof(globals), 0, UINT64_MAX, globals.data());
      seen = {};
      saw_constants = false;
      Check(!internal::Observe(context, true, pass.groups), "read-only TAA observer");
      return seen.ue4_program;
    };
    const auto expected = stencil ? Ue4Program::TAAU : Ue4Program::TAA;
    publish(db::State::CONFIRMED, pass.inputs[3].format);
    Check(observe() == expected && observe() == expected && saw_constants && !seen.graph.accepted,
          "declared t4/t5 history and actual M/D reach the UE4 reader without graph discovery");
    publish(db::State::CONFIRMED, DXGI_FORMAT_R32G32_FLOAT);
    Check(observe() == Ue4Program::NONE, "a conflicting SRV format cannot select the fixed reader");
    publish(db::State::LEARNING, pass.inputs[3].format);
    Check(observe() == Ue4Program::NONE, "a learning hint still needs normal discovery");
    db::program::Publish(nullptr);
    Check(observe() == Ue4Program::NONE, "revoked shader no longer selects the fixed reader");
    if (stencil) {
      // A known pass can use another supported HDR color format without
      // changing its D and sparse M bindings.
      fixture.pass.shader.crc32 = ue4::SHADER_CRC32;
      fixture.pass.shader.size = ue4::SHADER_BYTES;
      Check(SUCCEEDED(fixture.shader->SetPrivateData(internal::SHADER_KEY, sizeof(pass.shader), &pass.shader)),
            "known scaled shader metadata");
      publish(db::State::CONFIRMED, pass.inputs[3].format, DXGI_FORMAT_R16G16B16A16_FLOAT);
      Check(observe() == Ue4Program::NONE && saw_constants, "fixed reader keeps independently matched M and D");
      publish(db::State::CONFIRMED, DXGI_FORMAT_R32G32_FLOAT);
      Check(observe() == Ue4Program::NONE, "the known reader does not claim a conflicting M rule");
#if defined(NR_NEXUS_DEV_CONTROL)
      Check(seen.ue4_depth.layout == 71 && !seen.ue4_motion.layout, "the matching D rule survives");
      publish(db::State::CONFIRMED, DXGI_FORMAT_UNKNOWN);
      Check(observe() == Ue4Program::NONE && seen.ue4_depth.layout == 71 && !seen.ue4_motion.layout,
            "a depth-only rule remains visible on the known pass without graph discovery");
#endif
      db::program::Publish(nullptr);
    }
    Reset(context);
  }
  SetObserver(nullptr);
}

void CheckKnownPassContinuity(ID3D11Device* device, ID3D11DeviceContext* context) {
  ue4::test::Fixture taau;
  Check(taau.SetupTaau(context, 32, 24, 64, 48), "known TAAU continuity fixture");
  SetObserver(+[](ID3D11DeviceContext*, const Pass& pass, const Resources& resources) noexcept {
    seen = pass;
    ue4::Fields fields;
    saw_constants = !resources.view_valid && ue4::ReadView(pass, resources, &fields) && !fields.layout;
    return false;
  }, ue4::SHADER_CRC32, ue4::TAAU_SHADER_CRC32, true);
  const auto observe = [&](bool discover, bool write_globals = true) {
    const auto& frame = taau.pass.frame;
    OnPresent(context, frame.sequence, frame.width, frame.height, true, frame.epoch,
              taau.resources.outputs[0].Get(), discover, discover ? MotionFamily::eUnreal4 : MotionFamily::eNone);
    Check(taau.Advance(), "advance TAAU history");
    // Only b0 is visible to the CPU. The shader still has the current b1 binding.
    if (write_globals) {
      const auto& globals = taau.resources.globals;
      internal::constants.Write(reinterpret_cast<uintptr_t>(device), reinterpret_cast<uintptr_t>(taau.globals.Get()),
                                sizeof(globals), 0, UINT64_MAX, globals.data());
    }
    Check(!internal::Observe(context, true, taau.pass.groups) && seen.frame.sequence == frame.sequence
          && ue4::Matches(seen), "known TAAU pass reaches the production observer");
    return saw_constants;
  };
  Check(!observe(true), "first dispatch learns TAAU bindings");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(ArmCapture(4, ue4::TAAU_SHADER_CRC32), "capture alongside known TAAU");
#endif
  Check(observe(true), "decode with graph discovery active");
  Check(observe(false) && observe(false), "closing discovery retains current TAAU globals");
  Check(observe(true), "reopening discovery retains current TAAU globals");
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto status = CaptureStatus();
  Check(status["error"] == "" && status["armed"] && status["captured"] == 3, "family hints do not interrupt capture");
#endif
  // Toggle in the middle of a still-armed interval, before OnPresent
  // retires its graph. A clear must not capture the old segment.
  auto& tracker = discovery::window.tracker;
  Check(!!tracker && internal::constants.globals.count, "armed graph and constant mirror");
  const auto edges = tracker->scene.trace.Size();
  const auto next = internal::constants.globals.next;
  renodx::addons::dlss5::scene_feed::SetEnabled(false);
  const auto& globals = taau.resources.globals;
  internal::constants.Write(reinterpret_cast<uintptr_t>(device), reinterpret_cast<uintptr_t>(taau.globals.Get()),
                            sizeof(globals), 0, UINT64_MAX, globals.data());
  discovery::Transfer(context, taau.resources.outputs[0].Get(), nullptr, discovery::graph::Kind::Clear);
  Check(next == internal::constants.globals.next && edges == tracker->scene.trace.Size(),
        "disabled discovery cannot record writes before Present");
  renodx::addons::dlss5::scene_feed::SetEnabled(true);
  Check(!observe(true), "a new discovery generation must relearn the same bindings");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(CaptureStatus()["error"] == "source_changed", "generation change interrupts capture");
  CancelCapture();
#endif
  Check(observe(true) && !observe(false, false) && observe(true), "only fresh writes survive discovery changes");
  Reset(context);
  SetObserver(nullptr);
}

void Run() {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                                   nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)), "WARP");
  ComPtr<ID3D11InfoQueue> info;
  Check(SUCCEEDED(device.As(&info)), "debug info");
  constexpr char source[] = R"(
Texture2D<float4> color : register(t1);
Texture2D<float> depth : register(t2);
Texture2D<float4> motion : register(t3);
Texture2D<float4> history : register(t5);
RWTexture2D<float4> target : register(u0);
cbuffer Globals : register(b0) { float4 args[29]; };
cbuffer View : register(b1) { float4 values[145]; };
float4 Read(uint2 p) {
  return color[p] + history[p] * args[28] + motion[p] + depth[p] * values[144];
}
[numthreads(8, 8, 1)]
void CS(uint3 p : SV_DispatchThreadID) { target[p.xy] = Read(p.xy); }
float4 PS(float4 p : SV_Position) : SV_Target { return Read(uint2(p.xy)); }
)";
  const auto compile = [text = source](bool compute) {
    ComPtr<ID3DBlob> code, stripped;
    Check(SUCCEEDED(D3DCompile(text, sizeof(source), nullptr, nullptr, nullptr, compute ? "CS" : "PS",
                               compute ? "cs_5_0" : "ps_5_0", 0, 0, &code, nullptr)), "compile fixture");
    Check(SUCCEEDED(D3DStripShader(code->GetBufferPointer(), code->GetBufferSize(),
                                   D3DCOMPILER_STRIP_REFLECTION_DATA, &stripped)), "strip RDEF");
    return stripped;
  };
  const auto cs = compile(true);
  const auto ps = compile(false);
  ComPtr<ID3D11ComputeShader> compute;
  ComPtr<ID3D11PixelShader> pixel;
  Check(SUCCEEDED(device->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, &compute)), "CS");
  Check(SUCCEEDED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel)), "PS");
  internal::TagShader(compute.Get(), cs->GetBufferPointer(), cs->GetBufferSize(), true);
  internal::TagShader(pixel.Get(), ps->GetBufferPointer(), ps->GetBufferSize(), false);
  const auto crc = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(cs->GetBufferPointer()), cs->GetBufferSize());

  constexpr UINT WIDTH = 32, HEIGHT = 16;
  std::array<uint64_t, WIDTH * HEIGHT> pixels{};
  for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = 0x1000200030004000ull + i;
  const auto make_texture = [&](DXGI_FORMAT format, UINT flags) {
    const D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                                    .Format = format, .SampleDesc = {.Count = 1}, .BindFlags = flags};
    const D3D11_SUBRESOURCE_DATA data{.pSysMem = pixels.data(), .SysMemPitch = WIDTH * 8};
    ComPtr<ID3D11Texture2D> texture;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)), "texture");
    return texture;
  };
  const auto make_view = [&](DXGI_FORMAT format, bool depth = false) {
    const auto texture = make_texture(depth ? DXGI_FORMAT_R32G8X24_TYPELESS : format,
                                      D3D11_BIND_SHADER_RESOURCE | (depth ? D3D11_BIND_DEPTH_STENCIL : 0));
    const D3D11_SHADER_RESOURCE_VIEW_DESC desc{.Format = format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
                                               .Texture2D = {.MipLevels = 1}};
    ComPtr<ID3D11ShaderResourceView> view;
    Check(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), &desc, &view)), "SRV");
    return view;
  };
  const auto color = make_view(DXGI_FORMAT_R16G16B16A16_FLOAT);
  const auto depth = make_view(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, true);
  const auto motion = make_view(DXGI_FORMAT_R16G16B16A16_UNORM);
  const auto history = make_view(DXGI_FORMAT_R16G16B16A16_FLOAT);
  ID3D11ShaderResourceView* inputs[]{color.Get(), depth.Get(), motion.Get(), color.Get(), history.Get()};
  const auto target = make_texture(DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS);
  ComPtr<ID3D11UnorderedAccessView> uav;
  ComPtr<ID3D11RenderTargetView> rtv;
  Check(SUCCEEDED(device->CreateUnorderedAccessView(target.Get(), nullptr, &uav)), "UAV");
  Check(SUCCEEDED(device->CreateRenderTargetView(target.Get(), nullptr, &rtv)), "RTV");
  context->CSSetShader(compute.Get(), nullptr, 0);
  context->CSSetShaderResources(1, 5, inputs);
  context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);

  ComPtr<ID3D11DeviceContext1> ranged;
  Check(SUCCEEDED(context.As(&ranged)), "D3D11.1 range");
  std::array<uint8_t, 4096> constants{};
  for (size_t i = 0; i < constants.size(); ++i) constants[i] = static_cast<uint8_t>(i >> 4);
  const D3D11_BUFFER_DESC cb_desc{.ByteWidth = 4096, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  const D3D11_SUBRESOURCE_DATA initial{.pSysMem = constants.data()};
  ComPtr<ID3D11Buffer> cb;
  Check(SUCCEEDED(device->CreateBuffer(&cb_desc, &initial, &cb)), "CB");
  ID3D11Buffer* buffers[]{cb.Get(), cb.Get()};
  const UINT offsets[]{16, 48};
  const UINT lengths[]{32, 160};
  ranged->CSSetConstantBuffers1(0, 2, buffers, offsets, lengths);

  auto& mirror = internal::constants;
  mirror.Begin(context.Get(), false);
  Check(mirror.active_device.load() == 0, "no device-wide callbacks before first useful binding");
  Resources cached{};
  mirror.Read(context.Get(), &cached);
  Check(mirror.active_device.load() == reinterpret_cast<uintptr_t>(device.Get()), "learned device");
  Check(!cached.constants_valid && !cached.globals_valid && !cached.view_valid && cached.view_bound
        && cached.globals_buffer.Get() == cb.Get() && cached.globals_bytes == 4096
        && cached.globals_offset == 256 && cached.globals_size == 512
        && cached.view_buffer.Get() == cb.Get() && cached.view_bytes == 4096 && cached.view_offset == 768
        && cached.view_size == 2560, "bound subrange does not establish CPU bytes");
  const auto handle = reinterpret_cast<uintptr_t>(cb.Get());
  const auto updated = [&] {
    context->UpdateSubresource(cb.Get(), 0, nullptr, constants.data(), 0, 0);
    mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), handle, constants.size(), 0, UINT64_MAX, constants.data());
    mirror.Read(context.Get(), &cached);
    Check(cached.constants_valid && cached.globals_valid && cached.view_valid && cached.view_bound
          && !std::memcmp(cached.globals.data(), constants.data() + 256, cached.globals.size())
          && !std::memcmp(cached.view.data(), constants.data() + 768, cached.view.size()), "CS range from CPU update");
  };
  updated();
  internal::OnConstantMap(nullptr, {.handle = handle}, 0, UINT64_MAX, reshade::api::map_access::write_discard, nullptr);
  mirror.Read(context.Get(), &cached);
  Check(!cached.constants_valid, "write mapping invalidates earlier bytes");
  updated();
  internal::OnConstantCopy(nullptr, {}, {.handle = handle});
  mirror.Read(context.Get(), &cached);
  Check(!cached.constants_valid, "copy invalidates earlier bytes");
  updated();
  mirror.Begin(context.Get(), true);
  mirror.Read(context.Get(), &cached);
  Check(!cached.constants_valid, "fresh writes required each frame");
  updated();
  mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), handle, constants.size(), 256, 32, constants.data());
  mirror.Read(context.Get(), &cached);
  Check(!cached.constants_valid, "partial update cannot complete a previous write");
  updated();
  internal::OnConstantDestroy(nullptr, {.handle = handle});
  mirror.Read(context.Get(), &cached);
  Check(!cached.constants_valid, "recycled allocation cannot reuse removed data");

  {
    namespace db = renodx::addons::dlss5::scene_feed::database;
    constexpr char temporal[] = R"(
Texture2D<float4> scene : register(t0);
cbuffer Dimensions : register(b0) { float2 size : packoffset(c0); float2 tail : packoffset(c37); };
cbuffer Rays : register(b1) { float4 lens; float2 distanceAB; };
cbuffer Phase : register(b2) {
  float2 jitter : packoffset(c1); float2 render : packoffset(c14.z);
  float horizontal : packoffset(c30.z); float vertical : packoffset(c31.z); float2 eye : packoffset(c47);
};
cbuffer Temporal : register(b5) { float2 phase : packoffset(c7); };
float4 PS(float4 p : SV_Position) : SV_Target {
  return lens + scene[uint2(p.xy)] + float4(size + tail + render + eye, jitter + float2(horizontal, vertical) + phase + distanceAB);
}
)";
    ComPtr<ID3DBlob> code;
    Check(SUCCEEDED(D3DCompile(temporal, sizeof(temporal), nullptr, nullptr, nullptr, "PS", "ps_5_0",
                               0, 0, &code, nullptr)), "compile addressed PS");
    ComPtr<ID3D11PixelShader> shader;
    Check(SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)),
          "addressed PS");
    const auto fingerprint = renodx::utils::hash::ComputeCRC32(
        static_cast<const uint8_t*>(code->GetBufferPointer()), code->GetBufferSize());
    auto catalog = std::make_shared<db::program::Index>();
    auto& program = catalog->Add(db::Api::DX11, false, db::program::Hash::CRC32, fingerprint);
    program.Get(db::Field::DIMENSIONS) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
                                          .value = "float2", .words = {0, 0}, .count = 2};
    program.Get(db::Field::JITTER) = {.state = db::State::CONFIRMED, .slot = 2, .method = "shader.cbv",
                                      .value = "uv+-", .words = {2, 16}, .count = 2};
    db::program::Publish(std::move(catalog));
    internal::TagShader(shader.Get(), code->GetBufferPointer(), code->GetBufferSize(), false);
    Pass pass{};
    UINT bytes = sizeof(pass.shader);
    Check(SUCCEEDED(shader->GetPrivateData(internal::SHADER_KEY, &bytes, &pass.shader))
              && pass.shader.reflected && pass.shader.buffers[2], "live PS b2 declaration");
    pass.graph = {.temporal = true, .accepted = true, .color = 0, .width = WIDTH, .height = HEIGHT};
    pass.input_count = 1;
    pass.inputs[0] = {.id = 1, .width = WIDTH, .height = HEIGHT, .kind = Kind::COLOR};
    ranged->PSSetConstantBuffers1(0, 1, buffers, offsets, lengths);
    ranged->PSSetConstantBuffers1(2, 1, buffers, offsets + 1, lengths + 1);
    mirror.Read(context.Get(), &cached, false, &pass);
    Check(!cached.phase_size && !cached.globals_valid_bytes, "the first PS range cannot use the CS shadow");
    auto upload = constants;
    const std::array size{16.f, 8.f}, phase{.25f / 16, -.125f / 8};
    std::memcpy(upload.data() + 256, size.data(), sizeof(size));
    std::memcpy(upload.data() + 768 + 16, phase.data(), sizeof(phase));
    context->UpdateSubresource(cb.Get(), 0, nullptr, upload.data(), 0, 0);
    mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), handle, upload.size(), 0, UINT64_MAX, upload.data());
    mirror.Read(context.Get(), &cached, false, &pass);
    Check(cached.phase_size == sizeof(phase) && !std::memcmp(cached.phase_bytes.data(), phase.data(), sizeof(phase))
              && pass.graph.part && pass.graph.width == 16 && pass.graph.height == 8,
          "PS phase and render size use independent range-relative byte offsets");
    mirror.Invalidate(handle, internal::ConstantSource::MAP);
    mirror.Read(context.Get(), &cached, false, &pass);
    Check(!cached.phase_size && !cached.globals_valid_bytes, "a mapped range cannot retain the old pixel phase");
    const D3D11_BUFFER_DESC desc{.ByteWidth = cb_desc.ByteWidth, .Usage = D3D11_USAGE_DYNAMIC,
                                 .BindFlags = D3D11_BIND_CONSTANT_BUFFER, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
    ComPtr<ID3D11Buffer> streamed;
    Check(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &streamed)), "dynamic addressed CB");
    ranged->PSSetConstantBuffers1(0, 1, streamed.GetAddressOf(), offsets, lengths);
    ranged->PSSetConstantBuffers1(2, 1, streamed.GetAddressOf(), offsets + 1, lengths + 1);
    mirror.Read(context.Get(), &cached, false, &pass);
    pass.graph.width = WIDTH;
    pass.graph.height = HEIGHT;
    const reshade::api::resource dynamic_id{reinterpret_cast<uintptr_t>(streamed.Get())};
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(streamed.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)), "targeted write discard");
    internal::OnConstantMap(nullptr, dynamic_id, 0, UINT64_MAX, reshade::api::map_access::write_discard, &mapped.pData);
    std::memcpy(mapped.pData, upload.data(), upload.size());
    internal::OnConstantUnmap(nullptr, dynamic_id);
    context->Unmap(streamed.Get(), 0);
    mirror.Read(context.Get(), &cached, false, &pass);
    Check(cached.mapped_constants == 5 && !cached.globals_valid_bytes && !cached.globals_valid && !cached.view_valid
              && cached.phase_size == sizeof(phase) && !std::memcmp(cached.phase_bytes.data(), phase.data(), sizeof(phase))
              && pass.graph.width == 16 && pass.graph.height == 8,
          "Unmap supplies the addressed words without certifying a generic CB mirror");
    mirror.Begin(context.Get(), true);
    mirror.Read(context.Get(), &cached, false, &pass);
    Check(!cached.mapped_constants && !cached.phase_size, "mapped observations expire with the application frame");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(ConstantStatus()["cpu"]["unmap"]["samples"] == 1, "only the targeted Unmap is timed");
#endif
    internal::OnConstantDestroy(nullptr, dynamic_id);
    Check(!mirror.globals.mapped.resource && !mirror.phase.mapped.resource,
          "a recycled address cannot inherit the previous buffer's mapped read ranges");
    const UINT longer = 48;
    ranged->PSSetConstantBuffers1(0, 1, buffers, offsets, &longer);
    ranged->PSSetConstantBuffers1(2, 1, buffers + 1, offsets + 1, lengths + 1);
    for (bool split : {true, false}) {
      auto next = std::make_shared<db::program::Index>();
      auto& target = next->Add(db::Api::DX11, false, db::program::Hash::CRC32, fingerprint);
      const uint32_t slot = split ? 2u : 0u;
      target.Get(db::Field::DIMENSIONS) = {.state = db::State::CONFIRMED, .slot = slot, .method = "shader.cbv",
                                           .value = "float2", .words = {slot, split ? 232u : 592u}, .count = 2};
      if (split) {
        target.Get(db::Field::JITTER) = {.state = db::State::CONFIRMED, .slot = 2, .method = "shader.cbv",
                                         .value = "ndc-+", .words = {2, 488, 504}, .count = 3};
      }
      db::program::Publish(std::move(next));
      pass.graph.width = WIDTH;
      pass.graph.height = HEIGHT;
      mirror.Read(context.Get(), &cached, false, &pass);
      Check(!cached.phase_size, "a new sparse layout cannot inherit an old upload");
      std::memcpy(upload.data() + (split ? 768 + 232 : 256 + 592), size.data(), sizeof(size));
      std::memcpy(upload.data() + 768 + 488, &phase[0], sizeof(float));
      std::memcpy(upload.data() + 768 + 504, &phase[1], sizeof(float));
      context->UpdateSubresource(cb.Get(), 0, nullptr, upload.data(), 0, 0);
      mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), handle, upload.size(), 0, UINT64_MAX, upload.data());
      mirror.Read(context.Get(), &cached, false, &pass);
      Check(cached.phase_size == (split ? 16u : 8u) && cached.phase_slot == slot
                && pass.graph.width == 16 && pass.graph.height == 8, "compact split layout or late b0 dimensions");
      if (split) {
        const internal::PassConstants words(pass, cached);
        const auto& location = target.Get(db::Field::JITTER);
        float x, y;
        Check(words.Read(location, 1, &x) && words.Read(location, 2, &y) && x == phase[0] && y == phase[1],
              "two non-contiguous phase components in a separately bound CB");
      }
    }
    {
      auto next = std::make_shared<db::program::Index>();
      auto& target = next->Add(db::Api::DX11, false, db::program::Hash::CRC32, fingerprint);
      target.Get(db::Field::JITTER) = {.state = db::State::CONFIRMED, .slot = 5, .method = "shader.cbv",
                                       .value = "pixels--", .words = {5, 112}, .count = 2};
      target.Get(db::Field::CAMERA) = {.state = db::State::CONFIRMED, .slot = 2, .method = "shader.cbv",
                                       .value = "vp-prev-column-jittered", .words = {2, 704, 512, 640, 352}, .count = 5};
      db::program::Publish(std::move(next));
      ranged->PSSetConstantBuffers1(2, 1, streamed.GetAddressOf(), offsets + 1, lengths + 1);
      ranged->PSSetConstantBuffers1(5, 1, streamed.GetAddressOf(), offsets, lengths);
      mirror.Read(context.Get(), &cached, false, &pass);
      Check(SUCCEEDED(context->Map(streamed.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)), "mapped camera");
      internal::OnConstantMap(nullptr, dynamic_id, 0, UINT64_MAX, reshade::api::map_access::write_discard, &mapped.pData);
      std::memcpy(mapped.pData, upload.data(), upload.size());
      internal::OnConstantUnmap(nullptr, dynamic_id);
      context->Unmap(streamed.Get(), 0);
      mirror.Read(context.Get(), &cached, false, &pass);
      Check(cached.camera_slot == 2 && cached.phase_slot == 5 && cached.mapped_constants == 12
                && cached.camera_size == 204 && cached.phase_size == 8
                && !std::memcmp(cached.camera_bytes.data(), upload.data() + 768 + 704, 64)
                && !std::memcmp(cached.camera_bytes.data() + 64, upload.data() + 768 + 512, 64)
                && !std::memcmp(cached.camera_bytes.data() + 128, upload.data() + 768 + 640, 64)
                && !std::memcmp(cached.camera_bytes.data() + 192, upload.data() + 768 + 352, 12)
                && !std::memcmp(cached.phase_bytes.data(), upload.data() + 256 + 112, 8),
            "only the bound b2 camera and b5 phase ranges share a mapped upload");
    }
    {
      auto next = std::make_shared<db::program::Index>();
      auto& target = next->Add(db::Api::DX11, false, db::program::Hash::CRC32, fingerprint);
      target.Get(db::Field::CAMERA) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
                                       .value = "view-ray-prev-xyw", .words = {0, 432, 480, 1, 0}, .count = 5};
      db::program::Publish(std::move(next));
      ranged->PSSetConstantBuffers1(1, 1, buffers + 1, offsets + 1, lengths + 1);
      mirror.Read(context.Get(), &cached, false, &pass);
      mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), handle, upload.size(), 0, UINT64_MAX, upload.data());
      mirror.Read(context.Get(), &cached, false, &pass);
      Check(!cached.camera_size && cached.phase_slot == 0 && cached.phase_size == 64
                && !std::memcmp(cached.phase_bytes.data(), upload.data() + 256 + 464, 48)
                && !std::memcmp(cached.phase_bytes.data() + 48, upload.data() + 256 + 528, 16)
                && !std::memcmp(cached.view.data(), upload.data() + 768, 24),
            "the b0 camera tail skips previous Z without losing the b1 ray parameters");
    }
    {
      auto next = std::make_shared<db::program::Index>();
      auto& target = next->Add(db::Api::DX11, false, db::program::Hash::CRC32, fingerprint);
      target.Get(db::Field::CAMERA) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.cbv",
                                       .value = "inverse-vp-origin", .words = {0, 16, 80}, .count = 3};
      target.Get(db::Field::DEPTH) = {.state = db::State::CONFIRMED, .slot = 0, .method = "shader.srv",
                                      .value = "srv", .count = 1};
      db::program::Publish(std::move(next));
      auto& input = pass.inputs[0];
      input = {.id = 7, .width = WIDTH, .height = HEIGHT, .format = DXGI_FORMAT_R32_FLOAT, .kind = Kind::DEPTH};
      discovery::ProgramRoles::ShaderBindings projection;
      const auto roles = discovery::ProgramRoles::Read(&pass, &projection);
      Check(roles.depth == 0 && projection, "the depth reader requests its matched camera independently of motion");
      mirror.Read(context.Get(), &cached, false, &pass, projection);
      const std::array<float, 16> inverse{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 10, 0};
      const std::array origin{10.f, 12.f, 18.f};
      std::memcpy(upload.data() + 256 + 16, inverse.data(), sizeof(inverse));
      std::memcpy(upload.data() + 256 + 80, origin.data(), sizeof(origin));
      context->UpdateSubresource(cb.Get(), 0, nullptr, upload.data(), 0, 0);
      mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), handle, upload.size(), 0, UINT64_MAX, upload.data());
      mirror.Read(context.Get(), &cached, false, &pass, projection);
      const auto pose = internal::PassConstants(pass, cached).RelativeProjection(projection->Get(db::Field::CAMERA));
      discovery::DepthSource source;
      source.Begin(true);
      source.Sampled(input, make_texture(DXGI_FORMAT_R32_TYPELESS, D3D11_BIND_SHADER_RESOURCE), 32, true, {WIDTH, HEIGHT});
      source.SampledCamera(pose);
      Check(source.AtTemporalPass(context.Get(), input.id) == input.id
                && source.image.camera.world_to_clip[3] == -10. && source.image.camera.world_to_clip[15] == -18.,
            "the sampled device depth copy carries the absolute camera");
      source.Draw(input, 1, true, true, {WIDTH, HEIGHT});
      Check(source.AtTemporalPass(context.Get(), input.id) == input.id && !source.image.camera,
            "a new depth write cannot inherit the sampled pose");
    }
    db::program::Publish(nullptr);
    mirror.Read(context.Get(), &cached, false, &pass);
    Check(!mirror.phase.range.size && !mirror.camera.range.size, "unmatched shader releases the targeted slots");
    ID3D11Buffer* empty = nullptr;
    context->PSSetConstantBuffers(0, 1, &empty);
    context->PSSetConstantBuffers(1, 1, &empty);
    context->PSSetConstantBuffers(2, 1, &empty);
    context->PSSetConstantBuffers(5, 1, &empty);
    mirror.Read(context.Get(), &cached);
  }

  const D3D11_BUFFER_DESC dynamic_desc{.ByteWidth = 8192, .Usage = D3D11_USAGE_DYNAMIC,
                                       .BindFlags = D3D11_BIND_CONSTANT_BUFFER, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
  ComPtr<ID3D11Buffer> dynamic;
  Check(SUCCEEDED(device->CreateBuffer(&dynamic_desc, nullptr, &dynamic)), "dynamic b1");
  updated();
  D3D11_MAPPED_SUBRESOURCE mapped{};
  Check(SUCCEEDED(context->Map(dynamic.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)), "game write map");
  internal::OnConstantMap(nullptr, {.handle = reinterpret_cast<uintptr_t>(dynamic.Get())}, 0, UINT64_MAX,
                          reshade::api::map_access::write_discard, nullptr);
  std::memset(mapped.pData, 0, dynamic_desc.ByteWidth);
  context->Unmap(dynamic.Get(), 0);
  context->CSSetConstantBuffers(1, 1, dynamic.GetAddressOf());
  mirror.Read(context.Get(), &cached);
  Check(cached.globals_valid && cached.view_bound && !cached.view_valid && !cached.constants_valid
        && cached.view_buffer.Get() == dynamic.Get() && cached.view_bytes == 8192
        && !cached.view_offset && cached.view_size == 8192, "updated b0 and write-mapped bound b1 stay independent");
  const UINT short_offset = 16, short_count = 32;
  ranged->CSSetConstantBuffers1(1, 1, dynamic.GetAddressOf(), &short_offset, &short_count);
  mirror.Read(context.Get(), &cached);
  Check(cached.globals_valid && !cached.view_bound && !cached.view_valid && !cached.constants_valid
        && cached.view_bytes == 8192 && cached.view_offset == 256 && cached.view_size == 512, "short b1 rejected");
  ID3D11Buffer* unbound = nullptr;
  context->CSSetConstantBuffers(1, 1, &unbound);
  mirror.Read(context.Get(), &cached);
  Check(cached.globals_valid && !cached.view_bound && !cached.view_valid && !cached.constants_valid
        && !cached.view_buffer && !cached.view_bytes && !cached.view_offset && !cached.view_size, "b1 unbound");
  ranged->CSSetConstantBuffers1(0, 2, buffers, offsets, lengths);
  mirror.Begin(nullptr, false);
  SetObserver(&ObservePass, crc);
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto idle = ConstantStatus()["cpu"];
#endif
  OnPresent(context.Get(), 1, WIDTH, HEIGHT, false, 7);
  const auto dispatch = [&] { return internal::Observe(context.Get(), true, {4, 2, 1}); };
  Check(!dispatch() && calls == 0, "disabled");
#if defined(NR_NEXUS_DEV_CONTROL)
  internal::OnConstantMap(nullptr, {.handle = handle}, 0, UINT64_MAX, reshade::api::map_access::write_discard, nullptr);
  Check(ConstantStatus()["cpu"] == idle, "no CPU timing when inactive");
#endif
  OnPresent(context.Get(), 2, WIDTH, HEIGHT, true, 7);
  Check(!dispatch() && calls == 1, "observation is not interception");
  Check(seen.shader.reflected && seen.shader.crc32 == crc && seen.shader.threads[0] == 8 && seen.shader.threads[1] == 8
        && seen.shader.generation && seen.shader.globals_registers == 29 && seen.shader.view_registers == 145
        && !seen.shader.taa_srvs
        && seen.frame.sequence == 3 && seen.frame.epoch == 7 && seen.input_count == 4 && seen.output_count == 1
        && seen.colors == 2 && seen.depths == 1 && seen.motions == 1 && seen.inputs[1].depth_stencil
        && seen.inputs[3].slot == 5 && seen.inputs[3].id != seen.inputs[0].id, "stripped CS, stale undeclared t4 excluded");
  const auto id = seen.inputs[3].id;
  intercept = true;
  Check(!saw_constants, "first dispatch only learns the constant ranges");
  updated();
  Check(dispatch() && calls == 2 && seen.inputs[3].id == id && saw_constants,
        "opt-in observer with CPU constants and stable generation");
#if defined(NR_NEXUS_DEV_CONTROL)
  for (unsigned i = 0; i < 127; ++i) {
    internal::OnConstantMap(nullptr, {.handle = handle}, 0, UINT64_MAX, reshade::api::map_access::write_discard, nullptr);
  }
  const auto costs = ConstantStatus()["cpu"];
  const auto delta = [&](const char* stage, const char* metric) {
    return costs[stage][metric].get<uint64_t>() - idle[stage][metric].get<uint64_t>();
  };
  Check(costs["qpc_frequency"].get<uint64_t>() > 0 && costs["windows"] == 1
        && delta("dispatch", "calls") == 2 && delta("dispatch", "samples") == 1 && delta("draw", "calls") == 0
        && delta("bindings", "samples") == 2 && delta("constant_read", "samples") == 3
        && delta("observer", "samples") == 2 && delta("map", "calls") == 127 && delta("map", "samples") == 1,
        "sampled callback costs separate observer from binding work");
#endif
  intercept = false;
  SetObserver(&ObservePass, crc + 1);
  OnPresent(context.Get(), 3, WIDTH, HEIGHT, true, 7);
  Check(!dispatch() && calls == 2 && !mirror.active_device.load(), "wrong shader leaves write callbacks dormant");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(ConstantStatus()["active"] && !ConstantStatus()["tracking"].get<bool>(), "unlearned trace");
#endif

#if defined(NR_NEXUS_DEV_CONTROL)
  Check(!ArmCapture(0) && !ArmCapture(33) && !ArmCapture(3, 0, 0, 3), "invalid capture");
  Check(ArmCapture(3, 0, 14, 8) && !ArmCapture(3), "single capture");
  OnPresent(context.Get(), 4, WIDTH, HEIGHT, true, 7);
  for (uint64_t sequence = 5; sequence <= 8; ++sequence) {
    Check(!dispatch() && calls == 2 && !mirror.active_device.load(), "DEV capture must not broaden observer filter");
    context->Dispatch(4, 2, 1);
    context->Flush();
    OnPresent(context.Get(), sequence, WIDTH, HEIGHT, true, 7);
  }
  for (uint64_t i = 9; i < 35 && CaptureStatus()["pending"] != 0; ++i) {
    Sleep(1);
    OnPresent(context.Get(), i, WIDTH, HEIGHT, true, 7);
  }
  const auto status = CaptureStatus();
  std::cout << status.dump() << '\n';
  Check(status["ready"] == 3 && status["error"] == "" && status["shader"] == crc, "capture ready");
  const auto directory = std::filesystem::path("capture-" + status["session"].get<std::string>());
  Check(SaveCapture(directory) && CaptureStatus()["saved"] == 3, "save");
  for (uint64_t sequence = 6; sequence <= 8; ++sequence) {
    std::ifstream stream(directory / std::format("{}-1.json", sequence));
    const auto record = nlohmann::json::parse(stream);
    Check(record["frame"] == sequence && record["bindings_complete"] && !record.contains("decoded")
          && record["inputs"].size() == 4
          && record["constant_buffers"].size() == 2 && record["candidates"].size() == 4, "manifest");
    for (const auto& plane : record["candidates"]) {
      std::ifstream file(directory / plane["file"].get<std::string>(), std::ios::binary);
      std::array<uint64_t, 14 * 8> contents{};
      file.read(reinterpret_cast<char*>(contents.data()), sizeof(contents));
      Check(file.good() && file.peek() == EOF && plane["x"] == 9 && plane["y"] == 4, "tight rows");
      for (size_t i = 0; i < contents.size(); ++i) {
        Check(contents[i] == pixels[WIDTH * (i / 14 + 4) + i % 14 + 9], "native crop bytes");
      }
    }
    for (const auto& part : record["constant_buffers"]) {
      std::ifstream file(directory / part["file"].get<std::string>(), std::ios::binary);
      const auto slot = part["slot"].get<uint32_t>();
      const auto size = part["size"].get<uint32_t>();
      std::vector<uint8_t> bytes(size);
      file.read(reinterpret_cast<char*>(bytes.data()), size);
      Check(file.good() && file.peek() == EOF && size == lengths[slot] * 16 && part["offset"] == offsets[slot] * 16
            && std::memcmp(bytes.data(), constants.data() + offsets[slot] * 16, size) == 0, "ranged CB bytes");
    }
  }
  Check(ArmCapture(1, crc), "rearm");
  OnPresent(context.Get(), 40, WIDTH, HEIGHT, true, 7);
  dispatch();
  OnPresent(context.Get(), 41, WIDTH, HEIGHT, true, 7);
  dispatch();
  OnPresent(context.Get(), 42, WIDTH, HEIGHT, true, 8);
  Check(CaptureStatus()["error"] == "source_changed" && CaptureStatus()["pending"] == 0, "epoch invalidation");
  CancelCapture();
  SetObserver(nullptr);
  Check(ArmCapture(1, crc), "arm without production observer");
  OnPresent(context.Get(), 50, WIDTH, HEIGHT, false, 9);
  Check(internal::active_context.load() == context.Get(), "DEV standalone armed");
  dispatch();
  CancelCapture();
  Check(internal::active_context.load() == nullptr && !CaptureStatus()["armed"].get<bool>(), "cancel without another present");
  Check(ArmCapture(1, crc), "restart on a different epoch");
  OnPresent(context.Get(), 90, WIDTH, HEIGHT, false, 10);
  dispatch();
  OnPresent(context.Get(), 91, WIDTH, HEIGHT, false, 10);
  dispatch();
  context->Flush();
  for (uint64_t i = 92; i < 119 && CaptureStatus()["pending"] != 0; ++i) {
    Sleep(1);
    OnPresent(context.Get(), i, WIDTH, HEIGHT, false, 10);
  }
  Check(CaptureStatus()["ready"] == 1 && CaptureStatus()["error"] == "" && !internal::active_context.load(),
        "standalone DEV poll completes and turns off observations");
  CancelCapture();
#endif

  SetObserver(&ObservePass, crc + 1, crc);
  OnPresent(context.Get(), 55, WIDTH, HEIGHT, false, 11);
  Check(!internal::active_context.load() && !dispatch() && calls == 2, "dual filter idle");
  OnPresent(context.Get(), 56, WIDTH, HEIGHT, true, 11);
  Check(!dispatch() && calls == 3 && !saw_constants, "alternate shader learns fresh ranges");
  updated();
  Check(!dispatch() && calls == 4 && saw_constants, "alternate shader observes current constants");
  SetObserver(&ObservePass, crc + 1);
  Check(!dispatch() && !internal::active_context.load(), "removing alternate ends its window immediately");
  OnPresent(context.Get(), 57, WIDTH, HEIGHT, true, 11);
  Check(!dispatch() && calls == 4, "primary alone excludes prior alternate");
  SetObserver(&ObservePass, crc, crc + 1);
  OnPresent(context.Get(), 58, WIDTH, HEIGHT, true, 11);
  Check(!dispatch() && calls == 5, "primary retained in dual filter");
  ID3D11UnorderedAccessView* empty = nullptr;
  context->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
  context->PSSetShader(pixel.Get(), nullptr, 0);
  context->PSSetShaderResources(1, 5, inputs);
  context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
  const D3D11_VIEWPORT viewport{.Width = WIDTH, .Height = HEIGHT, .MaxDepth = 1};
  context->RSSetViewports(1, &viewport);
  intercept = true;
  SetObserver(&ObservePass, 0, 0, true);
  OnPresent(context.Get(), 59, WIDTH, HEIGHT, true, 8);
  Check(!internal::active_draws.load() && !internal::Observe(context.Get(), false) && calls == 5,
        "compute-only observer does not receive draws");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(ArmCapture(1), "arm PS diagnostics alongside compute-only observation");
  OnPresent(context.Get(), 60, WIDTH, HEIGHT, true, 8);
  Check(internal::active_draws.load() && !internal::Observe(context.Get(), false)
        && CaptureStatus()["passes"].size() == 1 && calls == 5, "diagnostic PS does not reach CS observer");
  CancelCapture();
  Check(!internal::active_draws.load() && internal::active_context.load() == context.Get(),
        "cancel deactivates draws without disabling compute");
#endif
  SetObserver(&ObservePass);
  OnPresent(context.Get(), 61, WIDTH, HEIGHT, true, 8);
  Check(internal::active_draws.load(), "hot switch to a draw observer");
  Check(!internal::Observe(context.Get(), false) && seen.shader.reflected && !seen.compute && seen.input_count == 4,
        "PS observations never suppress draws");
  {
    namespace db = renodx::addons::dlss5::scene_feed::database;
    auto catalog = std::make_shared<db::program::Index>();
    for (const bool cs_stage : {false, true}) {
      auto& program = catalog->Add(db::Api::DX11, cs_stage, db::program::Hash::CRC32,
                                   cs_stage ? crc : seen.shader.crc32);
      const auto srv = [&](db::Field field, uint32_t slot) {
        program.Get(field) = {.state = db::State::CONFIRMED, .slot = slot, .method = "shader.srv",
                              .value = "srv", .words = {slot}, .count = 1};
      };
      srv(db::Field::COLOR, 1);
      srv(db::Field::DEPTH, 2);
      srv(db::Field::MOTION, 3);
      srv(db::Field::HISTORY, 5);
      program.Get(db::Field::PASS) = {.state = db::State::CONFIRMED, .slot = 0,
                                      .method = "shader.output", .value = (cs_stage ? "uav" : "rtv"),
                                      .words = {0}, .count = 1};
    }
    // The graph receives the earlier geometry write. Both source readers
    // must obtain their COM resources from the live shader bindings.
    db::program::Publish(std::move(catalog));
    intercept = false;
    for (const bool cs_stage : {false, true}) {
      if (cs_stage) {
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
      }
      OnPresent(context.Get(), 62 + cs_stage, WIDTH, HEIGHT, true, 8, target.Get(), true,
                MotionFamily::eNone, true, 0, nullptr, {}, true);
      auto& tracker = *discovery::window.tracker;
      discovery::Geometry draw{.depth = seen.inputs[1], .viewport = viewport, .depth_reversed = true,
                               .depth_writable = true};
      draw.depth.format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
      draw.colors[0] = seen.inputs[0];
      draw.colors[1] = seen.inputs[2];
      tracker.Draw(draw, 1);
      Check(!(cs_stage ? dispatch() : internal::Observe(context.Get(), false)) && seen.compute == cs_stage,
            "directed observation changed the original pass");
      const auto proof = FinishGraph(context.Get(), 63 + cs_stage, 8, WIDTH, HEIGHT, target.Get());
      Check(tracker.scene.last.directedDepth == seen.inputs[1].id && tracker.scene.last.directedMotion == seen.inputs[2].id
            && proof.independent_depth == seen.inputs[1].id && proof.motion == seen.inputs[2].id
            && tracker.SelectedDepth().image.plane && tracker.velocity.Field(context.Get(), proof.motion)
            && !proof.confirmed, "actual PS/CS texture bindings must not require a temporal substitution");
    }
    // The CS writes a separate resource. Only its later PS use can
    // associate that producer with a displayed pass and a readable SRV.
    auto producers = std::make_shared<db::program::Index>();
    producers->Add(db::Api::DX11, true, db::program::Hash::CRC32, crc).Get(db::Field::MOTION) = {
        .state = db::State::CONFIRMED, .slot = 0, .method = "shader.uav", .value = "uav"};
    db::program::Publish(std::move(producers));
    auto velocity = make_texture(DXGI_FORMAT_R16G16B16A16_FLOAT,
                                 D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE);
    ComPtr<ID3D11UnorderedAccessView> write;
    ComPtr<ID3D11ShaderResourceView> sample;
    Check(SUCCEEDED(device->CreateUnorderedAccessView(velocity.Get(), nullptr, &write))
          && SUCCEEDED(device->CreateShaderResourceView(velocity.Get(), nullptr, &sample)), "producer views");
    const D3D11_BUFFER_DESC counts{.ByteWidth = 16, .BindFlags = D3D11_BIND_UNORDERED_ACCESS};
    const D3D11_UNORDERED_ACCESS_VIEW_DESC count_view{.Format = DXGI_FORMAT_R32_UINT,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER, .Buffer = {.NumElements = 4}};
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11UnorderedAccessView> counters;
    Check(SUCCEEDED(device->CreateBuffer(&counts, nullptr, &buffer))
          && SUCCEEDED(device->CreateUnorderedAccessView(buffer.Get(), &count_view, &counters)), "auxiliary UAV");
    OnPresent(context.Get(), 64, WIDTH, HEIGHT, true, 8, target.Get(), true, MotionFamily::eNone, true, 0, nullptr, {}, true);
    context->CSSetUnorderedAccessViews(0, 1, write.GetAddressOf(), nullptr);
    context->CSSetUnorderedAccessViews(4, 1, counters.GetAddressOf(), nullptr);
    Check(!dispatch(), "producer must execute normally");
    context->Dispatch(4, 2, 1);
    context->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
    context->CSSetUnorderedAccessViews(4, 1, &empty, nullptr);
    context->PSSetShaderResources(3, 1, sample.GetAddressOf());
    context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    Check(!internal::Observe(context.Get(), false) && !seen.compute, "producer consumer draw");
    const auto result = FinishGraph(context.Get(), 65, 8, WIDTH, HEIGHT, target.Get());
    auto& graph = *discovery::window.tracker;
    Check(graph.scene.last.directedMotion == seen.inputs[2].id && result.motion == seen.inputs[2].id
          && graph.velocity.Field(context.Get(), result.motion).image == velocity, "CS u0 to actual PS t3 read");
    context->PSSetShaderResources(3, 1, motion.GetAddressOf());
    auto attachments = std::make_shared<db::program::Index>();
    auto& linearize = attachments->Add(db::Api::DX11, false, db::program::Hash::CRC32, seen.shader.crc32);
    linearize.Get(db::Field::DEPTH) = {.state = db::State::CONFIRMED, .slot = 0, .format = DXGI_FORMAT_D32_FLOAT,
        .method = "shader.dsv", .value = "dsv", .words = {0}, .count = 1};
    linearize.Get(db::Field::DEPTH).layout = 78;
    linearize.GetWrite(db::Field::DEPTH) = {.state = db::State::CONFIRMED, .slot = 0,
        .method = "shader.rtv", .value = "rtv.linear", .words = {0}, .count = 1};
    db::program::Publish(std::move(attachments));
    const auto actual_depth = make_texture(DXGI_FORMAT_R32_TYPELESS, D3D11_BIND_DEPTH_STENCIL);
    const D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc{.Format = DXGI_FORMAT_D32_FLOAT,
        .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D, .Flags = D3D11_DSV_READ_ONLY_DEPTH};
    ComPtr<ID3D11DepthStencilView> dsv;
    Check(SUCCEEDED(device->CreateDepthStencilView(actual_depth.Get(), &dsv_desc, &dsv)), "read-only depth view");
    context->OMSetRenderTargets(1, rtv.GetAddressOf(), dsv.Get());
    for (uint64_t n = 65; n < 67; ++n) {
      OnPresent(context.Get(), n, WIDTH, HEIGHT, true, 8, target.Get(), true, MotionFamily::eNone, true);
      auto& tracker = *discovery::window.tracker;
      const Surface owner{.id = internal::SurfaceId(actual_depth.Get()), .width = WIDTH, .height = HEIGHT,
          .format = dsv_desc.Format, .storage = DXGI_FORMAT_R32_TYPELESS, .kind = Kind::DEPTH, .depth_stencil = true};
      if (n == 65) tracker.Draw({.depth = owner, .viewport = viewport, .depth_reversed = true, .depth_writable = true}, 1);
      Check(!internal::Observe(context.Get(), false) && seen.input_count == 4, "DSV must not add a shader resource");
      const auto final = FinishGraph(context.Get(), n + 1, 8, WIDTH, HEIGHT, target.Get());
      if (n == 65) {
        Check(tracker.scene.last.directedDepth == owner.id && final.independent_depth == owner.id
              && tracker.SelectedDepth().image.plane, "OM DSV lost to a different depth SRV");
#if defined(NR_NEXUS_DEV_CONTROL)
        Check(final.depth_rule.layout == 78 && std::string_view(final.depth_rule.MethodName()) == "shader.dsv",
              "DSV reported the linear RTV producer");
#endif
      } else {
        Check(!tracker.scene.last.directedDepth && !final.independent_depth, "read-only DSV manufactured a new frame");
      }
    }
    context->OMSetRenderTargets(0, nullptr, nullptr);
    db::program::Publish(nullptr);
    std::cout << "PASS WARP directed PS/CS resources and read-only DSV from current DX11 bindings\n";
  }
  Reset(context.Get());
  const auto before = calls;
  Check(!internal::active_draws.load() && !internal::Observe(context.Get(), false) && calls == before, "detached");
  CheckProgramTaa(device.Get(), context.Get());
  CheckKnownPassContinuity(device.Get(), context.Get());
#if defined(NR_NEXUS_DEV_CONTROL)
  // Reproduce the real discovery order: a PS, a different CS with equal
  // geometry and a later, uniquely identified TAA shader.
  SetObserver(nullptr);
  ue4::test::Fixture scaled;
  Check(scaled.SetupTaau(context.Get(), 40, 23, 52, 30), "scaled shared permutation");
  scaled.pass.shader.crc32 = ue4::SHADER_CRC32;
  scaled.pass.shader.size = ue4::SHADER_BYTES;
  Check(ArmCapture(1), "scaled discovery");
  OnPresent(context.Get(), 98, 52, 30, false, 12);
  internal::CapturePass(context.Get(), internal::state.current.capture, scaled.pass, scaled.resources);
  Check(CaptureStatus()["passes"][0]["layout"] == "taau", "shared permutation reports upsampling");
  CancelCapture();
  ue4::test::Fixture taa;
  Check(taa.Setup(context.Get(), WIDTH, HEIGHT), "known temporal layout");
  const auto scout = [&](bool include_exact) {
    Check(ArmCapture(1), "auto discovery");
    OnPresent(context.Get(), 100, WIDTH, HEIGHT, false, 12);
    const auto session = internal::state.current.capture;
    Pass first = taa.pass;
    first.compute = false;
    first.shader.crc32 = 0x8A9EB2D1;
    internal::CapturePass(context.Get(), session, first, taa.resources);
    Pass second = taa.pass;
    second.index = 2;
    second.shader.crc32 = 0x37A2D4CA;
    internal::CapturePass(context.Get(), session, second, taa.resources);
    if (include_exact) {
      Check(!dispatch(), "pass discovery never takes over");
    }
    OnPresent(context.Get(), 101, WIDTH, HEIGHT, false, 12);
    return CaptureStatus();
  };
  const auto ambiguous = scout(false);
  Check(ambiguous["ambiguous"] && ambiguous["error"] == "ambiguous_pass" && ambiguous["passes"].size() == 2
        && ambiguous["passes"][0]["score"] == ambiguous["passes"][1]["score"]
        && ambiguous["captured"] == 0, "equal generic evidence retains alternatives without auto-selection");
  CancelCapture();
  const auto selected = scout(true);
  Check(selected["shader"] == ue4::SHADER_CRC32 && selected["layout_match"] && !selected["ambiguous"].get<bool>()
        && selected["passes"].size() == 3 && selected["passes"][2]["layout_match"]
        && selected["passes"][2]["layout"] == "taa", "verified layout wins");
  const auto globals_id = reinterpret_cast<uintptr_t>(taa.globals.Get());
  const auto view_id = reinterpret_cast<uintptr_t>(taa.view.Get());
  mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), globals_id, sizeof(taa.resources.globals), 0, UINT64_MAX,
               taa.resources.globals.data());
  internal::OnConstantMap(nullptr, {.handle = view_id}, 0, UINT64_MAX, reshade::api::map_access::write_discard, nullptr);
  Check(!dispatch() && CaptureStatus()["captured"] == 1, "auto selection captured the validated layout");
  const auto split = ConstantStatus();
  Check(split["reads"] == 2 && split["both_valid"] == 0 && split["b0"]["updates"] == 1
        && split["b0"]["valid"] && split["b1"]["maps"] == 1 && !split["b1"]["valid"].get<bool>()
        && split["b1"]["source"] == "map", "per-slot update and write-map attribution");
  CancelCapture();
  Check(!ConstantStatus()["active"].get<bool>(), "passive trace released");
  SetObserver(&ObservePass, ue4::SHADER_CRC32);
  OnPresent(context.Get(), 102, WIDTH, HEIGHT, true, 12);
  const auto write_pair = [&] {
    mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), globals_id, sizeof(taa.resources.globals), 0, UINT64_MAX,
                 taa.resources.globals.data(), internal::ConstantSource::INITIAL);
    mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), view_id, sizeof(taa.resources.view), 0, UINT64_MAX,
                 taa.resources.view.data());
  };
  intercept = false;
  write_pair();
  dispatch();
  Check(!saw_constants, "passive observations must not prime production bindings");
  OnPresent(context.Get(), 103, WIDTH, HEIGHT, true, 12);
  write_pair();
  dispatch();
  const auto resumed = ConstantStatus();
  Check(saw_constants && resumed["tracking"] && resumed["learning_reads"] == 1 && resumed["both_valid"] == 1
        && resumed["b0"]["unknown"] == 1 && resumed["b0"]["initial"] == 1
        && resumed["b1"]["unknown"] == 1 && resumed["b1"]["updates"] == 1 && resumed["b1"]["maps"] == 0,
        "learning read before tracking, then a fresh valid pair");
  Reset();
  SetObserver(nullptr);
  ue4::test::Fixture taau;
  Check(taau.SetupTaau(context.Get(), WIDTH / 2, HEIGHT / 2, WIDTH, HEIGHT), "half-size temporal layout");
  const auto upscaled = scout(true);
  const auto& last = upscaled["passes"][2];
  Check(upscaled["shader"] == ue4::TAAU_SHADER_CRC32 && upscaled["layout_match"] && !upscaled["ambiguous"].get<bool>()
        && last["layout"] == "taau" && last["input_width"] == WIDTH / 2 && last["input_height"] == HEIGHT / 2
        && last["width"] == WIDTH && last["height"] == HEIGHT, "verified half-size layout wins over equal scores");
  ID3D11ShaderResourceView* missing = nullptr;
  context->CSSetShaderResources(3, 1, &missing);
  Check(!dispatch() && CaptureStatus()["captured"] == 0, "selected shader without current motion is skipped");
  taau.Bind();
  Check(!dispatch() && CaptureStatus()["captured"] == 1, "restored half-size layout captured");
  CancelCapture();
  context->CSSetShaderResources(4, 1, &missing);
  Check(ArmCapture(1), "scout incomplete layout");
  OnPresent(context.Get(), 110, WIDTH, HEIGHT, false, 13);
  dispatch();
  OnPresent(context.Get(), 111, WIDTH, HEIGHT, false, 13);
  const auto incomplete = CaptureStatus();
  Check(incomplete["shader"] == 0 && !incomplete["passes"][0]["layout_match"].get<bool>()
        && !incomplete["passes"][0].contains("layout") && incomplete["error"] == "layout_mismatch",
        "known CRC alone cannot identify or auto-select a layout");
  CancelCapture();
  Check(ArmCapture(1, ue4::TAAU_SHADER_CRC32), "explicit incomplete layout");
  OnPresent(context.Get(), 112, WIDTH, HEIGHT, false, 13);
  dispatch();
  OnPresent(context.Get(), 113, WIDTH, HEIGHT, false, 13);
  Check(!dispatch() && CaptureStatus()["captured"] == 1 && !CaptureStatus()["layout_match"].get<bool>(),
        "explicit capture retains unverified diagnostic access");
  CancelCapture();
  SetObserver(&ObservePass, ue4::SHADER_CRC32, ue4::TAAU_SHADER_CRC32);
  taau.Bind();
  OnPresent(context.Get(), 114, WIDTH, HEIGHT, true, 13);
  Check(!dispatch() && seen.shader.crc32 == ue4::TAAU_SHADER_CRC32 && ue4::Matches(seen),
        "dual observer sees the actual TAAU bindings after capture is turned off");
  Check(ArmCapture(1, ue4::TAAU_SHADER_CRC32, 4, 2), "arm paired raw and decoded crop");
  OnPresent(context.Get(), 115, WIDTH, HEIGHT, true, 13);
  dispatch();
  OnPresent(context.Get(), 116, WIDTH, HEIGHT, true, 13);
  const D3D11_BOX pair{6, 3, 0, 8, 4, 1};
  const std::array<std::array<uint16_t, 4>, 2> packed{{{49119, 40943, 0, 0}, {32767, 32767, 0, 0}}};
  context->UpdateSubresource(taau.resources.inputs[3].Get(), 0, &pair, packed.data(), sizeof(packed), 0);
  Check(!dispatch() && CaptureStatus()["captured"] == 1, "raw TAAU input queued");
  const auto session = internal::state.current.capture;
  ue4::Decoder decoder;
  ue4::Fields decoded;
  Check(decoder.Decode(context.Get(), seen, taau.resources, &decoded), "decode captured dispatch");
  auto wrong = decoded;
  ++wrong.frame.epoch;
  internal::CaptureDecoded(context.Get(), session, wrong, 116);
  wrong = decoded;
  ++wrong.pass_index;
  internal::CaptureDecoded(context.Get(), session, wrong, 116);
  internal::CaptureDecoded(context.Get(), session, decoded, 0);
  context->Flush();
  for (uint64_t i = 117; i < 144 && CaptureStatus()["pending"] != 0; ++i) {
    Sleep(1);
    OnPresent(context.Get(), i, WIDTH, HEIGHT, true, 13);
  }
  const auto paired = std::filesystem::path(std::format("capture-{}", session));
  Check(CaptureStatus()["ready"] == 1 && SaveCapture(paired), "save decoded guides with raw inputs");
  std::ifstream manifest(paired / std::format("{}-{}.json", seen.frame.sequence, seen.index));
  const auto record = nlohmann::json::parse(manifest);
  const auto& guides = record.at("decoded");
  Check(guides["type"] == "ue4" && guides["width"] == WIDTH / 2 && guides["height"] == HEIGHT / 2
        && guides["reference_frame"].is_null() && guides["camera_known"] && !guides["game_reset"].get<bool>()
        && guides["motion"] == reinterpret_cast<uintptr_t>(decoded.motion.Get())
        && guides["coverage"] == reinterpret_cast<uintptr_t>(decoded.coverage.Get())
        && guides["depth"] == reinterpret_cast<uintptr_t>(decoded.depth.Get()), "same dispatch and decoded resources");
  const auto read_plane = [&](const nlohmann::json& plane, DXGI_FORMAT format, auto* data) {
    std::ifstream file(paired / plane.at("file").get<std::string>(), std::ios::binary);
    file.read(reinterpret_cast<char*>(data->data()), sizeof(*data));
    Check(file.good() && file.peek() == EOF && plane["x"] == 6 && plane["y"] == 3
          && plane["width"] == 4 && plane["height"] == 2 && plane["format"] == uint32_t(format)
          && plane["row_pitch"] == sizeof(*data) / 2, "typed TAAU crop");
  };
  std::array<std::array<uint16_t, 4>, 8> raw{};
  std::array<std::array<uint16_t, 2>, 8> motion_crop{};
  std::array<uint8_t, 8> tags{};
  const auto& candidates = record.at("candidates");
  const auto velocity = std::find_if(candidates.begin(), candidates.end(), [](const auto& item) { return item["slot"] == 3; });
  Check(velocity != candidates.end(), "raw t3 retained");
  read_plane(*velocity, DXGI_FORMAT_R16G16B16A16_UNORM, &raw);
  read_plane(guides.at("coverage_plane"), DXGI_FORMAT_R8_UINT, &tags);
  read_plane(guides.at("motion_plane"), DXGI_FORMAT_R16G16_FLOAT, &motion_crop);
  using DirectX::PackedVector::XMConvertHalfToFloat;
  Check(raw[0] == packed[0] && raw[1] == packed[1] && raw[2] == std::array<uint16_t, 4>{}
        && tags == std::array<uint8_t, 8>{2, 2, 1, 1, 1, 1, 1, 1}
        && std::abs(XMConvertHalfToFloat(motion_crop[0][0]) + .5f) < .0004f
        && std::abs(XMConvertHalfToFloat(motion_crop[0][1]) - .25f) < .0004f
        && std::abs(XMConvertHalfToFloat(motion_crop[1][0])) < 1.e-6f
        && std::abs(XMConvertHalfToFloat(motion_crop[1][1])) < 1.e-6f
        && XMConvertHalfToFloat(motion_crop[2][0]) == .03125f, "moving, stationary and camera pixels");
  Reset();
#endif
  for (uint64_t i = 0; i < info->GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    info->GetMessage(i, nullptr, &size);
    std::vector<uint8_t> storage(size);
    auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
    Check(SUCCEEDED(info->GetMessage(i, message, &size)), "message");
    if (message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) throw std::runtime_error(message->pDescription);
  }
}
}  // namespace

int main() {
  try {
    Run();
    std::cout << "DX11 scene feed WARP passed\n";
#if defined(NR_NEXUS_DEV_CONTROL)
    std::cout << "PASS scene-feed-dx11 dev=1\n";
#else
    std::cout << "PASS scene-feed-dx11 dev=0\n";
#endif
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
