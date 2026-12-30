/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <DirectXPackedVector.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

// Count actual compiler entries without exposing a test hook in the decoder.
static unsigned shader_compiles = 0;
#define D3DCompile(...) (++shader_compiles, ::D3DCompile(__VA_ARGS__))
#include "../temporal/scene_ue4_dx11.hpp"
#undef D3DCompile
#include "../temporal/scene_constants_dx11.hpp"
#include "../sr/scene_gate_dx11.hpp"
#include "dx11_scene_test_gpu.hpp"
#include "scene_ue4_fixture.hpp"

namespace {

using namespace renodx::addons::dlss5::scene_feed::dx11;
using DirectX::PackedVector::XMConvertHalfToFloat;
using ue4::test::Fixture;

void Check(bool valid, const char* name) {
  if (!valid) throw std::runtime_error(name);
}

template <class Pixel>
std::vector<Pixel> Read(ID3D11DeviceContext* context, ID3D11Texture2D* texture) {
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  desc.BindFlags = 0;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  ComPtr<ID3D11Texture2D> staging;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "staging");
  context->CopyResource(staging.Get(), texture);
  std::vector<Pixel> pixels(static_cast<size_t>(desc.Width) * desc.Height);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "GPU completion");
  for (UINT y = 0; y < desc.Height; ++y) {
    std::memcpy(pixels.data() + y * desc.Width, static_cast<std::byte*>(mapped.pData) + y * mapped.RowPitch,
                desc.Width * sizeof(Pixel));
  }
  context->Unmap(staging.Get(), 0);
  return pixels;
}

void CheckBindings(const Fixture& fixture) {
  ComPtr<ID3D11ComputeShader> shader;
  auto* context = fixture.context.Get();
  context->CSGetShader(&shader, nullptr, nullptr);
  Check(shader == fixture.shader, "game CS restored");
  for (UINT i = 0; i < 4; ++i) {
    ComPtr<ID3D11UnorderedAccessView> uav;
    context->CSGetUnorderedAccessViews(i, 1, &uav);
    Check(uav.Get() == (i == 0 ? fixture.output.Get() : nullptr), "game UAVs restored");
  }
  for (UINT i = 0; i < fixture.srvs.size(); ++i) {
    ComPtr<ID3D11ShaderResourceView> srv;
    context->CSGetShaderResources(i, 1, &srv);
    Check(srv == fixture.srvs[i], "game SRVs restored");
  }
  ComPtr<ID3D11Buffer> buffer;
  context->CSGetConstantBuffers(0, 1, &buffer);
  Check(buffer == fixture.globals, "b0 restored");
  context->CSGetConstantBuffers(1, 1, &buffer);
  Check(buffer == fixture.view, "b1 restored");
}

void CheckMetadata(const Fixture& fixture) {
  const auto& pass = fixture.pass;
  ue4::Fields fields;
  Check(ue4::ReadView(pass, fixture.resources, &fields) && fields.camera_known
            && fields.pre_exposure_known && fields.previous_jitter_known, "valid CPU view");
  Check(fields.frame.sequence == pass.frame.sequence && fields.frame.epoch == pass.frame.epoch
            && fields.pass_index == pass.index && fields.width == pass.frame.width && fields.height == pass.frame.height
            && fields.output_id == pass.outputs[0].id && fields.history_id == pass.inputs[5].id
            && fields.depth_id == pass.inputs[2].id
            && fields.color_id == pass.inputs[1].id, "frame and surface identity");
  Check(std::abs(fields.jitter_x - 0.25f) < 1e-6f && std::abs(fields.jitter_y + 0.5f) < 1e-6f
            && fields.view_to_clip[8] == 0 && fields.view_to_clip[9] == 0
            && fields.clip_to_previous[8] == 0.25f, "pixel jitter and non-jittered projection");
  auto bad = pass;
  bad.inputs[3].width = 1;
  Check(!ue4::Matches(bad), "placeholder velocity");
  bad = pass;
  bad.shader.crc32 ^= 1;
  Check(!ue4::Matches(bad), "unknown permutation");
  bad = pass;
  bad.inputs[3].format = DXGI_FORMAT_R16G16_FLOAT;
  Check(!ue4::Matches(bad), "wrong encoding");
  bad = pass;
  bad.inputs[4].id = bad.inputs[1].id;
  Check(!ue4::Matches(bad), "mismatched stencil");
  bad = pass;
  bad.inputs[5].id = bad.outputs[0].id;
  Check(!ue4::Matches(bad), "aliased history");
  bad = pass;
  ++bad.groups[0];
  Check(!ue4::Matches(bad), "dispatch extent");
  auto cb = fixture.resources;
  cb.constants_valid = false;
  Check(!ue4::ReadView(pass, cb, &fields) && !fields.frame.sequence, "missing bytes clear previous fields");
  cb = fixture.resources;
  cb.globals[8] = std::byte{1};
  ue4::Fields cut_inputs;
  Check(!ue4::ReadView(pass, cb, &fields, &cut_inputs) && cut_inputs.game_reset && cut_inputs.frame.sequence == pass.frame.sequence,
        "integer camera cut invalidates reprojection, not the identified input frame");
  cb = fixture.resources;
  cb.globals[20 * 16] = std::byte{1};
  Check(!ue4::ReadView(pass, cb, &fields), "cropped TAA samples");
  cb = fixture.resources;
  std::memset(cb.view.data() + 126 * 16, 0, 8);
  Check(!ue4::ReadView(pass, cb, &fields), "jitter disagrees with projection");
  cb = fixture.resources;
  std::memset(cb.globals.data() + 28 * 16, 0, 8);
  Check(!ue4::ReadView(pass, cb, &fields), "TAA pixel offset disagrees with projection");
  cb = fixture.resources;
  const float reciprocal_pair[]{.125f, 8.f};
  const float history_scale = .75f;
  const float previous[]{-.5f / pass.frame.width, .25f / pass.frame.height};
  std::memcpy(cb.view.data() + 135 * 16 + 4, reciprocal_pair, sizeof(reciprocal_pair));
  std::memcpy(cb.view.data() + 126 * 16 + 8, previous, sizeof(previous));
  std::memcpy(cb.globals.data(), &history_scale, sizeof(history_scale));
  Check(ue4::ReadView(pass, cb, &fields) && fields.pre_exposure == .125f
            && fields.history_pre_exposure_scale == .75f && std::abs(fields.previous_jitter_x + .25f) < 1e-6f
            && std::abs(fields.previous_jitter_y + .125f) < 1e-6f, "real pre-exposure and previous jitter");
  std::memcpy(cb.view.data() + 135 * 16 + 8, &history_scale, sizeof(history_scale));
  Check(!ue4::ReadView(pass, cb, &fields), "inconsistent pre-exposure");
  cb = fixture.resources;
  cb.globals[24 * 16 + 3] = std::byte{0x3f};
  Check(!ue4::ReadView(pass, cb, &fields), "shifted output");
  cb = fixture.resources;
  const float bad_matrix = std::numeric_limits<float>::infinity();
  std::memcpy(cb.view.data() + 123 * 16, &bad_matrix, sizeof(float));
  Check(!ue4::ReadView(pass, cb, &fields), "nonfinite matrix");
  cb = fixture.resources;
  std::memset(cb.view.data() + 122 * 16, 0, 16);
  Check(!ue4::ReadView(pass, cb, &fields), "singular camera");
}

void CheckDispatch(ID3D11DeviceContext* context) {
  constexpr UINT W = 31, H = 19;
  std::vector<uint64_t> z(W * H, std::bit_cast<uint32_t>(0.25f));
  z[3] = 0;
  z[4] = std::bit_cast<uint32_t>(std::numeric_limits<float>::quiet_NaN());
  z[5] = std::bit_cast<uint32_t>(1.0f);
  Fixture fixture;
  Check(fixture.Setup(context, W, H, z), "pass setup");
  CheckMetadata(fixture);
  auto& pass = fixture.pass;
  auto& resources = fixture.resources;
  using Half4 = std::array<uint16_t, 4>;
  std::vector<Half4> encoded(W * H);
  encoded[1] = {49119, 40943, 0, 0};
  encoded[2] = {32767, 32767, 0, 0};
  context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, encoded.data(), W * sizeof(Half4), 0);
  ue4::Decoder decoder;
  ue4::Fields fields;
  const auto cold = shader_compiles;
  Check(decoder.Decode(context, pass, resources, &fields) && !fields.color, "guides only");
  CheckBindings(fixture);
  context->CSSetShaderResources(2, 1, fixture.srvs[4].GetAddressOf());
  Check(!decoder.Decode(context, pass, resources, &fields), "rebound stencil view on same depth resource");
  fixture.Bind();
  Check(decoder.Decode(context, pass, resources, &fields), "restored depth view");
  Check(shader_compiles == cold + 1, "repeated guide reads reuse the compute shader");
  const auto motion = Read<std::array<uint16_t, 2>>(context, fields.motion.Get());
  const auto depth = Read<float>(context, fields.depth.Get());
  const auto coverage = Read<uint8_t>(context, fields.coverage.Get());
  const auto vector = [&](size_t i, float x, float y, uint8_t source) {
    return std::abs(XMConvertHalfToFloat(motion[i][0]) - x) < .0004f
        && std::abs(XMConvertHalfToFloat(motion[i][1]) - y) < .0004f && coverage[i] == source;
  };
  Check(vector(0, .03125f, .0625f, 1) && vector(W * H - 1, .03125f, .0625f, 1), "camera and dispatch edge");
  Check(vector(1, -.5f, .25f, 2) && vector(2, 0, 0, 2), "dynamic signs and native zero");
  Check(vector(3, 0, 0, 1) && vector(4, 0, 0, 0) && vector(5, .125f, .25f, 1), "sky, invalid and near");
  Check(depth[0] == .25f && depth[1] == .25f && depth[3] == 0 && depth[4] == 0 && depth[5] == 1, "device Z");
  resources.globals[8] = std::byte{1};
  fixture.Bind();
  Check(decoder.Decode(context, pass, resources, &fields, true) && fields.game_reset && fields.discovered_motion
            && !fields.camera_known && !fields.color && fields.jitter_known && Read<float>(context, fields.depth.Get()) == depth,
        "a cut without prior CPU history keeps depth and current phase");
  const auto cut_mask = Read<uint8_t>(context, fields.coverage.Get());
  const auto cut_motion = Read<std::array<uint16_t, 2>>(context, fields.motion.Get());
  Check(cut_motion[1] == motion[1] && cut_motion[2] == motion[2]
            && cut_motion[0] == std::array<uint16_t, 2>{} && cut_motion.back() == std::array<uint16_t, 2>{},
        "a cut preserves current moving and stationary object vectors while removing previous-view motion");
  Check(cut_mask[0] == 0 && cut_mask[1] == 2 && cut_mask[2] == 2 && cut_mask.back() == 0,
        "explicit object motion and encoded zero survive; camera pixels stay missing on a cut");
  resources.globals[8] = std::byte{};
  fixture.Bind();
  fixture.UseGpuView();
  auto gpu = resources;
  gpu.view.fill(std::byte{0xff});  // No valid CPU bytes. The bound b1 is untouched.
  Check(decoder.Decode(context, pass, gpu, &fields, true) && !fields.color && !fields.camera_known
            && !fields.previous_jitter_known && !fields.pre_exposure_known
            && fields.clip_to_previous == std::array<float, 16>{} && fields.view_to_clip == std::array<float, 16>{}
            && fields.jitter_x == .25f && fields.jitter_y == -.5f && fields.history_pre_exposure_scale == 1.f,
        "GPU-only view exposes current b0 jitter but no CPU camera or private color");
  Check(Read<std::array<uint16_t, 2>>(context, fields.motion.Get()) == motion
            && Read<float>(context, fields.depth.Get()) == depth && Read<uint8_t>(context, fields.coverage.Get()) == coverage,
        "GPU-only view matches verified CPU motion and depth");
  Check(!decoder.Commit(context, pass, gpu, resources.inputs[5].Get()), "GPU-only view has no write ticket");
  CheckBindings(fixture);
  gpu.globals_valid = false;
  Check(!decoder.Decode(context, pass, gpu, &fields), "missing b0");
  gpu = resources;
  gpu.view_bound = false;
  Check(!decoder.Decode(context, pass, gpu, &fields), "unproven b1");
  gpu = resources;
  gpu.view_size -= 16;
  Check(!decoder.Decode(context, pass, gpu, &fields), "short b1 range");
  gpu = resources;
  gpu.view_buffer = fixture.globals;
  Check(!decoder.Decode(context, pass, gpu, &fields), "rebound b1");

  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  ComPtr<ID3D11DeviceContext1> ranged;
  Check(SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged))), "D3D11.1 range support");
  constexpr UINT FIRST = 16, COUNT = 160;
  std::array<std::byte, (FIRST + COUNT) * 16> data{};
  std::memcpy(data.data() + 16 * FIRST, resources.view.data(), resources.view.size());
  D3D11_BUFFER_DESC desc{.ByteWidth = sizeof(data), .Usage = D3D11_USAGE_DYNAMIC,
                         .BindFlags = D3D11_BIND_CONSTANT_BUFFER, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
  const D3D11_SUBRESOURCE_DATA initial{data.data()};
  gpu = resources;
  Check(SUCCEEDED(device->CreateBuffer(&desc, &initial, &gpu.view_buffer)), "dynamic b1");
  gpu.view_bytes = sizeof(data);
  gpu.view_offset = FIRST * 16;
  gpu.view_size = COUNT * 16;
  ranged->CSSetConstantBuffers1(1, 1, gpu.view_buffer.GetAddressOf(), &FIRST, &COUNT);
  Check(decoder.Decode(context, pass, gpu, &fields) && Read<uint8_t>(context, fields.coverage.Get()) == coverage,
        "live b1 nonzero offset");
  gpu.view_offset = 0;
  Check(!decoder.Decode(context, pass, gpu, &fields), "stale b1 offset on the same buffer");
  gpu = resources;
  const auto valid_view = resources.view;
  std::memset(resources.view.data() + 123 * 16, 0, 16);
  fixture.Bind();
  Check(decoder.Decode(context, pass, gpu, &fields), "camera failure retains depth and dynamic data");
  const auto rejected = Read<uint8_t>(context, fields.coverage.Get());
  Check(rejected[0] == 0 && rejected[1] == 2 && rejected[2] == 2 && rejected.back() == 0
            && Read<float>(context, fields.depth.Get()) == depth, "invalid GPU camera never reconstructs");
  resources.view = valid_view;
  fixture.UseCpuView();
  const float behind = -4.f;
  std::memcpy(resources.view.data() + 124 * 16 + 12, &behind, sizeof(behind));
  fixture.Bind();
  Check(decoder.Decode(context, pass, resources, &fields, true) && fields.color, "private color");
  const auto invalid = Read<uint8_t>(context, fields.coverage.Get());
  Check(invalid[0] == 0 && invalid[1] == 2 && invalid[5] == 0, "nonpositive homogeneous W");
  CheckBindings(fixture);
  auto changed = pass;
  ++changed.frame.sequence;
  Check(!decoder.Commit(context, changed, resources, fields.color.Get()), "no cross-frame commit");
  Check(decoder.Decode(context, pass, resources, &fields, true)
            && !decoder.Commit(context, pass, resources, resources.outputs[0].Get()), "no in-place alias");
  Check(Read<Half4>(context, resources.outputs[0].Get())[0] == Half4{0x4000, 0x4000, 0x4000, 0x4000},
        "preflight failure leaves original output");
  Check(decoder.Decode(context, pass, resources, &fields, true)
            && decoder.Commit(context, pass, resources, fields.color.Get())
            && !decoder.Commit(context, pass, resources, fields.color.Get()), "one output write");
  CheckBindings(fixture);
  const auto pixels = Read<Half4>(context, resources.outputs[0].Get());
  Check(pixels.front() == Half4{0x3c00, 0x3c00, 0x3c00, 0} && pixels.back() == pixels.front(), "RGB and zero alpha");
  resources.constants_valid = false;
  Check(!decoder.Decode(context, pass, resources, &fields) && !fields.motion && !fields.depth, "stale fields rejected");
  decoder.Reset();
  context->ClearState();
}

void CheckIndirect(ID3D11DeviceContext* context) {
  Fixture fixture;
  Check(fixture.Setup(context, 31, 19), "indirect fixture");
  auto& pass = fixture.pass;
  auto& resources = fixture.resources;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  // A distinctive fallback value also verifies that t0 and the original b1
  // are restored before the second indirect dispatch.
  constexpr char fallback[] = R"hlsl(
    Texture2D<float4> adaptation : register(t0);
    cbuffer View : register(b1) { float4 exposure : packoffset(c135); };
    RWTexture2D<float4> output : register(u0);
    [numthreads(8, 8, 1)]
    void main(uint3 tid : SV_DispatchThreadID) {
      uint2 extent;
      output.GetDimensions(extent.x, extent.y);
      if (all(tid.xy < extent)) output[tid.xy] = float4(exposure.y, adaptation.Load(int3(0,0,0)).x, exposure.z, .5);
    }
  )hlsl";
  ComPtr<ID3DBlob> code;
  Check(SUCCEEDED(D3DCompile(fallback, sizeof(fallback) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0",
                             0, 0, &code, nullptr))
            && SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &fixture.shader))
            && SUCCEEDED(fixture.shader->SetPrivateData(internal::SHADER_KEY, sizeof(pass.shader), &pass.shader)),
        "synthetic fallback");
  const float pair[]{.25f, 4.f};
  std::memcpy(resources.view.data() + 135 * 16 + 4, pair, sizeof(pair));
  fixture.UseGpuView();
  fixture.Bind();
  D3D11_BUFFER_DESC desc{.ByteWidth = 32, .MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS};
  ComPtr<ID3D11Buffer> arguments;
  Check(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &arguments)), "indirect arguments");
  const uint32_t use_private[]{pass.groups[0], pass.groups[1], 1, 0, 0, 0, 0, 0};
  const uint32_t use_original[]{0, 0, 0, 0, pass.groups[0], pass.groups[1], 1, 0};
  context->UpdateSubresource(arguments.Get(), 0, nullptr, use_private, 0, 0);
  ue4::Decoder decoder;
  const auto cold = shader_compiles;
  ue4::Fields fields;
  using Half4 = std::array<uint16_t, 4>;
  const auto prepare = [&] {
    return decoder.Decode(context, pass, resources, &fields, true, true) && fields.scene_linear
        && fields.color && !fields.pre_exposure_known && !fields.camera_known;
  };
  Check(prepare(), "GPU private color");
  Check(Read<Half4>(context, fields.color.Get()).front() == Half4{0x4400, 0x4400, 0x4400, 0x3c00}, "linear RGB");
  Check(!decoder.Commit(context, pass, resources, fields.color.Get()), "no unconditional GPU-only commit");
  Check(prepare() && !decoder.CommitIndirect(context, pass, resources, fields.color.Get(), fixture.globals.Get()),
        "illegal argument buffer rejected");
  Check(decoder.LastFailure() == ue4::WriteFailure::ARG_DESC, "argument failure classified");
  ComPtr<ID3D11Device> other;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                    &other, nullptr, nullptr)), "independent WARP device");
  D3D11_TEXTURE2D_DESC color_desc{};
  fields.color->GetDesc(&color_desc);
  ComPtr<ID3D11Texture2D> foreign_color;
  ComPtr<ID3D11Buffer> foreign_arguments;
  Check(SUCCEEDED(other->CreateTexture2D(&color_desc, nullptr, &foreign_color))
            && SUCCEEDED(other->CreateBuffer(&desc, nullptr, &foreign_arguments)), "foreign resources");
  Check(prepare() && !decoder.CommitIndirect(context, pass, resources, foreign_color.Get(), arguments.Get())
            && decoder.LastFailure() == ue4::WriteFailure::RESULT_DEVICE, "different result device");
  Check(prepare() && !decoder.CommitIndirect(context, pass, resources, fields.color.Get(), foreign_arguments.Get())
            && decoder.LastFailure() == ue4::WriteFailure::ARG_DEVICE, "different argument device");
  Check(prepare(), "prepare stale b0");
  context->CSSetConstantBuffers(0, 1, fixture.view.GetAddressOf());
  Check(!decoder.CommitIndirect(context, pass, resources, fields.color.Get(), arguments.Get())
            && decoder.LastFailure() == ue4::WriteFailure::GLOBALS, "rebound b0 rejected");
  fixture.Bind();
  Check(prepare(), "prepare stale t2");
  context->CSSetShaderResources(2, 1, fixture.srvs[4].GetAddressOf());
  Check(!decoder.CommitIndirect(context, pass, resources, fields.color.Get(), arguments.Get())
            && decoder.LastFailure() == ue4::WriteFailure::INPUT2, "rebound t2 rejected");
  fixture.Bind();
  Check(prepare(), "prepare stale u0");
  ID3D11UnorderedAccessView* unbound = nullptr;
  context->CSSetUnorderedAccessViews(0, 1, &unbound, nullptr);
  Check(!decoder.CommitIndirect(context, pass, resources, fields.color.Get(), arguments.Get())
            && decoder.LastFailure() == ue4::WriteFailure::OUTPUT, "missing u0 rejected");
  fixture.Bind();
  Check(Read<Half4>(context, resources.outputs[0].Get()).front() == Half4{0x4000, 0x4000, 0x4000, 0x4000},
        "failed indirect preflight leaves game output untouched");
  Check(prepare() && decoder.CommitIndirect(context, pass, resources, fields.color.Get(), arguments.Get())
            && !decoder.CommitIndirect(context, pass, resources, fields.color.Get(), arguments.Get()), "one transaction");
  CheckBindings(fixture);
  Check(Read<Half4>(context, resources.outputs[0].Get()).back() == Half4{0x3c00, 0x3c00, 0x3c00, 0},
        "private RGB re-exposed once with original alpha");
  std::memset(resources.view.data() + 123 * 16, 0, 16);
  fixture.Bind();
  context->UpdateSubresource(arguments.Get(), 0, nullptr, use_original, 0, 0);
  Check(prepare() && Read<Half4>(context, fields.color.Get()).front() == Half4{0, 0, 0, 0x3c00},
        "invalid view has finite private input");
  Check(decoder.CommitIndirect(context, pass, resources, fields.color.Get(), arguments.Get()), "submit original route");
  Check(shader_compiles == cold + 2, "GPU view keeps the decode and conditional write shaders across frames");
  CheckBindings(fixture);
  Check(Read<Half4>(context, resources.outputs[0].Get()).back() == Half4{0x3400, 0x3c00, 0x4400, 0x3800},
        "fallback executes original CS with game inputs");
  context->ClearState();
}

void CheckSharedPermutation(ID3D11DeviceContext* context) {
  Fixture fixture;
  constexpr UINT W = 40, H = 23;
  Check(fixture.SetupTaau(context, W, H, 52, 30), "shared TAA/TAAU fixture");
  auto& pass = fixture.pass;
  pass.shader.crc32 = ue4::SHADER_CRC32;
  pass.shader.size = ue4::SHADER_BYTES;
  auto& resources = fixture.resources;
  ue4::Fields fields;
  Check(ue4::ReadView(pass, resources, &fields) && fields.width == W && fields.height == H,
        "shared permutation uses active render extent");
  auto bad = resources;
  std::memset(bad.globals.data() + 28 * 16 + 8, 0, 8);
  Check(!ue4::ReadView(pass, bad, &fields), "shared permutation checks the upsampling ratio");
  pass.ue4_program = Ue4Program::TAA;
  pass.shader.taa_srvs = pass.input_count;
  Check(SUCCEEDED(fixture.shader->SetPrivateData(internal::SHADER_KEY, sizeof(pass.shader), &pass.shader)),
        "shared permutation shader metadata");
  std::vector<std::array<uint16_t, 4>> encoded(W * H);
  encoded[1] = {49119, 40943, 0, 0};
  encoded[2] = {32767, 32767, 0, 0};
  context->UpdateSubresource(resources.inputs[3].Get(), 0, nullptr, encoded.data(), W * sizeof(encoded[0]), 0);
  fixture.UseGpuView();
  ue4::Decoder decoder;
  Check(decoder.Decode(context, pass, resources, &fields, true), "shared rule decodes render-size guides");
  const auto mask = Read<uint8_t>(context, fields.coverage.Get());
  const auto motion = Read<std::array<uint16_t, 2>>(context, fields.motion.Get());
  Check(mask.size() == W * H && motion.size() == mask.size() && mask.back() == 1
            && XMConvertHalfToFloat(motion.back()[0]) == .03125f && XMConvertHalfToFloat(motion.back()[1]) == .0625f
            && mask[1] == 2 && std::abs(XMConvertHalfToFloat(motion[1][0]) + .5f) < .0004f
            && mask[2] == 2 && XMConvertHalfToFloat(motion[2][0]) == 0 && XMConvertHalfToFloat(motion[2][1]) == 0,
        "scaled shared layout reprojects only holes and preserves object motion including zero");
  context->ClearState();
}

void CheckUpsampling(ID3D11DeviceContext* context) {
  Fixture fixture;
  constexpr UINT W = 31, H = 19, OW = 62, OH = 38;
  Check(fixture.SetupTaau(context, W, H, OW, OH), "temporal upsampling fixture");
  auto& pass = fixture.pass;
  auto& resources = fixture.resources;
  ue4::Decoder decoder;
  ue4::Fields fields;
  Check(ue4::ReadView(pass, resources, &fields) && fields.width == W && fields.height == H
            && fields.frame.width == OW && fields.frame.height == OH && fields.camera_known
            && std::abs(fields.jitter_x - .25f) < 1e-6f && std::abs(fields.jitter_y + .5f) < 1e-6f,
        "independent render and history extents");
  auto wrong = pass;
  wrong.shader.size = ue4::SHADER_BYTES;
  Check(!ue4::Matches(wrong), "wrong TAAU byte count");
  auto cb = resources;
  cb.globals[8] = std::byte{1};
  Check(!ue4::ReadView(pass, cb, &fields), "TAAU camera cut");
  for (size_t index : {19u, 20u, 21u, 22u, 23u, 24u, 27u, 28u}) {
    cb = resources;
    std::memset(cb.globals.data() + index * 16, 0, 16);
    Check(!ue4::ReadView(pass, cb, &fields), "inconsistent TAAU extent, ratio or clamp");
  }
  // Simulate pool rounding independently of the actual sampled rectangle.
  auto padded = pass;
  cb = resources;
  for (size_t i = 1; i <= 4; ++i) {
    padded.inputs[i].width = W + 1;
    padded.inputs[i].height = H + 5;
  }
  const float allocation[]{32, 24, 1.f / 32, 1.f / 24};
  std::memcpy(cb.globals.data() + 19 * 16, allocation, sizeof(allocation));
  Check(ue4::ReadView(padded, cb, &fields) && fields.width == W && fields.height == H, "pool padding excluded");
  Check(decoder.Decode(context, pass, resources, &fields, true), "CPU-view TAAU");
  Check(!decoder.Commit(context, pass, resources, fields.color.Get())
            && decoder.LastFailure() == ue4::WriteFailure::RESULT_DESC, "render-size result cannot replace history");
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  D3D11_TEXTURE2D_DESC desc{};
  resources.outputs[0]->GetDesc(&desc);
  ComPtr<ID3D11Texture2D> scratch;
  ComPtr<ID3D11UnorderedAccessView> target;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &scratch))
            && SUCCEEDED(device->CreateUnorderedAccessView(scratch.Get(), nullptr, &target)), "TAAU SDK target");
  const float white[]{1, 1, 1, 1};
  context->ClearUnorderedAccessViewFloat(target.Get(), white);
  Check(decoder.Decode(context, pass, resources, &fields, true)
            && decoder.Commit(context, pass, resources, scratch.Get()) && decoder.LastFailure() == ue4::WriteFailure::NONE,
        "full-size CPU-approved history commit");
  using Half4 = std::array<uint16_t, 4>;
  Check(Read<Half4>(context, resources.outputs[0].Get()).back() == Half4{0x3c00, 0x3c00, 0x3c00, 0},
        "last output texel written");
  const auto output = fields.output_id;
  Check(fixture.Advance(.25f) && ue4::ReadView(pass, resources, &fields)
            && fields.history_id == output && fields.history_pre_exposure_scale == .25f
            && std::abs(fields.previous_jitter_x - .25f) < 1e-6f && std::abs(fields.jitter_x + .25f) < 1e-6f,
        "TAAU history and phase use render pixels");
  fixture.UseGpuView();
  Check(decoder.Decode(context, pass, resources, &fields, true, true) && fields.scene_linear,
        "GPU-only TAAU");
  const auto linear = Read<Half4>(context, fields.color.Get());
  const auto coverage = Read<uint8_t>(context, fields.coverage.Get());
  Check(linear.size() == W * H && linear.back() == Half4{0x4400, 0x4400, 0x4400, 0x3c00}
            && coverage.size() == W * H && coverage.back() == 1, "active guides and normalized RGB");
  const uint32_t groups[]{pass.groups[0], pass.groups[1], 1, 0, 0, 0, 0, 0};
  const D3D11_SUBRESOURCE_DATA initial{groups};
  const D3D11_BUFFER_DESC args{.ByteWidth = sizeof(groups), .MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS};
  ComPtr<ID3D11Buffer> arguments;
  Check(SUCCEEDED(device->CreateBuffer(&args, &initial, &arguments))
            && decoder.CommitIndirect(context, pass, resources, scratch.Get(), arguments.Get())
            && Read<Half4>(context, resources.outputs[0].Get()).back() == Half4{0x3400, 0x3400, 0x3400, 0},
        "GPU-only TAAU re-exposes full-size history");
  CheckBindings(fixture);
  context->ClearState();
}

void CheckViewRange(ID3D11DeviceContext* context, UINT registers) {
  Fixture fixture;
  Check(fixture.SetupEngine(context, false, false, registers), "short inferred declaration");
  auto& pass = fixture.pass;
  auto& resources = fixture.resources;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  D3D11_BUFFER_DESC desc{.ByteWidth = registers * 16, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  Check(SUCCEEDED(device->CreateBuffer(&desc, nullptr, fixture.view.ReleaseAndGetAddressOf())), "short View buffer");
  fixture.Bind();
  internal::Constants mirror;
  mirror.Begin(context, false);
  mirror.Read(context, &resources);
  const auto owner = reinterpret_cast<uintptr_t>(device.Get());
  mirror.Write(owner, reinterpret_cast<uintptr_t>(fixture.globals.Get()), resources.globals_bytes, 0, UINT64_MAX,
               resources.globals.data());
  mirror.Write(owner, reinterpret_cast<uintptr_t>(fixture.view.Get()), desc.ByteWidth, 0, UINT64_MAX, resources.view.data());
  mirror.Read(context, &resources);
  ue4::Decoder decoder;
  ue4::Fields fields;
  Check(pass.shader.view_registers == registers && resources.view_size == desc.ByteWidth
            && resources.view_valid_bytes == desc.ByteWidth && resources.constants_valid
            && decoder.Decode(context, pass, resources, &fields) && fields.camera_known,
        "inferred layout accepts a live b1 ending at or beyond c135");
  const auto previous = fields;
  mirror.Invalidate(reinterpret_cast<uintptr_t>(fixture.view.Get()), internal::ConstantSource::MAP);
  mirror.Read(context, &resources);
  Check(fixture.Advance() && !resources.view_valid_bytes
            && decoder.Decode(context, pass, resources, &fields, false, false, &previous) && !fields.camera_known
            && Read<uint8_t>(context, fields.coverage.Get()).back() == 1, "short write-mapped View remains GPU-only");
  auto foreign = fields;
  ++foreign.frame.sequence;
  bool pending = true;
  Check(!decoder.VerifyMotion(context, foreign, &pending) && !pending, "wrong frame is not a pending check");
  foreign = fields;
  ++foreign.frame.epoch;
  pending = true;
  Check(!decoder.VerifyMotion(context, foreign, &pending) && !pending && decoder.VerifyMotion(context, fields),
        "GPU evidence belongs to the current pass and epoch");
  const float mismatch = 0;
  std::memcpy(resources.view.data() + 126 * 16 + 8, &mismatch, sizeof(mismatch));
  fixture.Bind();
  Check(decoder.Decode(context, pass, resources, &fields, false, false, &previous)
        && Read<uint8_t>(context, fields.coverage.Get()).back() == 0
        && Read<float>(context, fields.depth.Get()).back() == .25f
        && !decoder.VerifyMotion(context, fields, &pending) && !pending,
        "a conflicting previous phase masks camera pixels on the GPU and retains current depth");
  pending = true;
  Check(decoder.Decode(context, pass, resources, &fields) && !decoder.VerifyMotion(context, fields, &pending) && !pending,
        "unrequested readback cannot reuse a previous dispatch");
  context->ClearState();
}

void CheckPacked(ID3D11DeviceContext* context, bool stencil) {
  Fixture fixture;
  Check(fixture.SetupEngine(context, stencil, false, 145, true), "native packed setup");
  auto& pass = fixture.pass;
  auto& resources = fixture.resources;
  ue4::Fields previous, fields;
  ue4::Decoder decoder;
  Check(pass.shader.globals_registers == 26, "reflected native globals");
  if (!stencil) {
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    D3D11_BUFFER_DESC desc{.ByteWidth = 26 * 16, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    Check(SUCCEEDED(device->CreateBuffer(&desc, nullptr, fixture.globals.ReleaseAndGetAddressOf())), "exact short globals");
    fixture.UseCpuView();
  }
  fixture.PackGaussian();
  Check(!ue4::KnownShader(pass.shader.crc32) && decoder.Decode(context, pass, resources, &previous)
        && previous.camera_known && previous.packed_globals && previous.jitter_x == .25f && previous.jitter_y == -.5f
        && previous.pre_exposure == 1 && Read<float>(context, previous.depth.Get()).back() == .25f,
        "normalized five-sample phase and confirmed camera");
  const auto reject = [&](auto& data, size_t offset, float value) {
    float saved;
    std::memcpy(&saved, data.data() + offset, sizeof(saved));
    std::memcpy(data.data() + offset, &value, sizeof(value));
    Check(!ue4::ReadView(pass, resources, &fields) && !fields.frame.sequence, "invalid packed evidence accepted");
    std::memcpy(data.data() + offset, &saved, sizeof(saved));
  };
  reject(resources.globals, 0, .5f);
  reject(resources.globals, 12 * 16, std::numeric_limits<float>::quiet_NaN());
  reject(resources.globals, 13 * 16, 0);
  reject(resources.globals, 22 * 16, 0);
  auto short_read = resources;
  short_read.constants_valid = short_read.globals_valid = false;
  short_read.globals_valid_bytes = 26 * 16 - 1;
  Check(!ue4::ReadView(pass, short_read, &fields), "partial packed register");
  auto other = pass;
  for (UINT count : {25u, 27u, 28u, 29u}) {
    other.shader.globals_registers = count;
    Check(!ue4::ReadView(other, resources, &fields), "unproven global layout accepted five weights");
  }
  reject(resources.view, 132 * 16, 31);
  reject(resources.view, 126 * 16, 0);
  fixture.PackGaussian(1.8f);
  Check(!ue4::ReadView(pass, resources, &fields), "different filter width accepted");
  fixture.UseGpuView();
  Check(fixture.Advance(), "packed history");
  fixture.PackGaussian();
  Check(decoder.Decode(context, pass, resources, &fields, true, true, &previous)
        && fields.scene_linear && !fields.camera_known && fields.history_id == previous.output_id
        && std::abs(fields.jitter_x + .25f) < 1.e-5f && std::abs(fields.jitter_y + .5f) < 1.e-5f
        && Read<uint8_t>(context, fields.coverage.Get()).back() == 1 && decoder.VerifyMotion(context, fields),
        "GPU packed phase proof and camera motion");
  // A coherent but different b1 jitter must fail even though the projection
  // and TemporalAAJitter entries still agree with one another.
  const float opposite = .5f / pass.graph.width;
  for (auto i : {30, 126}) std::memcpy(resources.view.data() + i * 16, &opposite, sizeof(opposite));
  fixture.Bind();
  Check(decoder.Decode(context, pass, resources, &fields, true, true, &previous)
        && Read<uint8_t>(context, fields.coverage.Get()).back() == 0 && !decoder.VerifyMotion(context, fields)
        && Read<float>(context, fields.depth.Get()).back() == .25f, "mismatched GPU phase retained reconstructed motion");
  fixture.PackGaussian();
  const float exposure[]{2, .5f};
  std::memcpy(resources.view.data() + 135 * 16 + 4, exposure, sizeof(exposure));
  fixture.Bind();
  Check(decoder.Decode(context, pass, resources, &fields, true, true, &previous)
        && Read<uint8_t>(context, fields.coverage.Get()).back() == 0 && !decoder.VerifyMotion(context, fields),
        "unproven packed exposure accepted by the GPU");
  fixture.UseCpuView();
  Check(!ue4::ReadView(pass, resources, &fields), "unproven packed exposure accepted by the CPU");
  CheckBindings(fixture);
  fixture = {};
  Check(fixture.SetupEngine(context, stencil, true, 145, true), "scaled packed setup");
  fixture.PackGaussian();
  Check(!ue4::ReadView(pass, resources, &fields), "native kernel incorrectly extended to upsampling");
  context->ClearState();
}

void CheckEngine(ID3D11DeviceContext* context, bool stencil, bool upscale) {
  Fixture fixture;
  Check(fixture.SetupEngine(context, stencil, upscale), "synthetic UE4 permutation");
  auto& pass = fixture.pass;
  auto& resources = fixture.resources;
  const auto history = stencil ? 5u : 4u;
  Check(!ue4::KnownShader(pass.shader.crc32) && pass.shader.taa_srvs == history + 1
            && pass.shader.globals_registers == 29 && pass.shader.view_registers == 145
            && pass.shader.generation && ue4::Matches(pass), "inferred declarations and graph");
  ue4::Fields fields;
  Check(ue4::ReadView(pass, resources, &fields) && fields.camera_known
            && fields.width == 32 && fields.height == 24 && fields.frame.width == (upscale ? 64u : 32u)
            && fields.history_id == pass.inputs[history].id && fields.shader_generation == pass.shader.generation
            && fields.jitter_known && !fields.discovered_motion
            && fields.layout == pass.graph.layout && fields.jitter_x == .25f && fields.jitter_y == -.5f,
        "UE4 history slot and pixel phase");
  auto bad = pass;
  bad.graph.accepted = false;
  Check(!ue4::Matches(bad), "unconfirmed display path");
  bad = pass;
  bad.graph.temporal = false;
  Check(!ue4::Matches(bad), "reflection without temporal history");
  bad = pass;
  bad.graph.history = 1;
  Check(!ue4::Matches(bad), "history role conflict");
  bad = pass;
  bad.inputs[1].width /= 2;
  bad.inputs[1].height /= 2;
  Check(!ue4::Matches(bad), "Diaphragm DOF half-resolution color");
  bad = pass;
  bad.inputs[3].width = bad.inputs[3].height = 1;
  Check(!ue4::Matches(bad), "camera cut velocity placeholder");
  bad = pass;
  bad.inputs[history].id = bad.inputs[2].id;
  Check(!ue4::Matches(bad), "history cannot alias depth");
  bad = pass;
  bad.shader.taa_srvs = 0;
  Check(!ue4::Matches(bad), "unknown or additional UAV declaration");
  bad = pass;
  bad.shader.view_registers = 135;
  Check(!ue4::Matches(bad), "undeclared pre-exposure register");
  bad = pass;
  bad.shader.globals_registers = 28;
  Check(!ue4::Matches(bad), "undeclared raster jitter");
  bad = pass;
  ++bad.shader.view_registers;
  Check(!ue4::ReadView(bad, resources, &fields), "declared View longer than bound range");
  bad = pass;
  --bad.graph.width;
  Check(!ue4::ReadView(bad, resources, &fields), "viewport and TAA bounds disagree");
  auto invalid = resources;
  invalid.globals_size -= 16;
  Check(!ue4::ReadView(pass, invalid, &fields), "short b0");
  invalid = resources;
  invalid.globals_buffer = resources.view_buffer;
  Check(!ue4::ReadView(pass, invalid, &fields), "b0 b1 alias");
  invalid = resources;
  invalid.globals[8] = std::byte{1};
  Check(!ue4::ReadView(pass, invalid, &fields), "cut flag");
  invalid = resources;
  const float beyond = .51f;
  std::memcpy(invalid.globals.data() + 28 * 16, &beyond, sizeof(beyond));
  invalid.constants_valid = invalid.view_valid = false;
  Check(!ue4::ReadView(pass, invalid, &fields), "unproven current jitter");
  // Large rotation is valid even though the diagonal is far from one.
  const float rotation[8]{.6f, .8f, 0, 0, -.8f, .6f, 0, 0};
  std::memcpy(resources.view.data() + 122 * 16, rotation, sizeof(rotation));
  fixture.Bind();
  ue4::Decoder decoder;
  Check(decoder.Decode(context, pass, resources, &fields, true) && fields.clip_to_previous[0] == .6f,
        "large inter-frame rotation");
  CheckBindings(fixture);
  bad = pass;
  ++bad.graph.layout;
  Check(!decoder.Commit(context, bad, resources, fields.color.Get())
            && decoder.LastFailure() == ue4::WriteFailure::TICKET, "layout changed before write");
  bad = pass;
  ++bad.shader.generation;
  Check(!decoder.Decode(context, bad, resources, &fields, true), "stale shader generation");
  invalid = resources;
  invalid.globals_bytes += 16;
  invalid.globals_offset = 16;
  Check(!decoder.Decode(context, pass, invalid, &fields, true), "b0 offset is rechecked on the context");
  const auto output = pass.outputs[0].id;
  Check(fixture.Advance(.5f), "advance engine history");
  fixture.UseGpuView();
  Check(decoder.Decode(context, pass, resources, &fields, true, true)
            && fields.scene_linear && !fields.camera_known && fields.history_id == output
            && fields.jitter_x == -.25f && fields.history_pre_exposure_scale == .5f,
        "GPU View uses updated history and render-size jitter");
  Check(Read<uint8_t>(context, fields.coverage.Get()).back() == 1, "full-area reconstruction");
  Check(!decoder.Commit(context, pass, resources, fields.color.Get()), "GPU-only never writes unconditionally");
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  D3D11_TEXTURE2D_DESC desc{};
  resources.outputs[0]->GetDesc(&desc);
  ComPtr<ID3D11Texture2D> scratch;
  ComPtr<ID3D11UnorderedAccessView> target;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &scratch))
            && SUCCEEDED(device->CreateUnorderedAccessView(scratch.Get(), nullptr, &target)), "engine SDK target");
  const float white[]{1, 1, 1, 1};
  context->ClearUnorderedAccessViewFloat(target.Get(), white);
  renodx::addons::dlss5::sr::scene_dx11::internal::Gate gate;
  const auto submit = [&](float last_x) {
    Check(decoder.Decode(context, pass, resources, &fields, true, true), "engine decode before gate");
    auto* args = gate.Prepare(context, {
        .width = fields.width, .height = fields.height, .reset = 1, .eligible = 1,
        .last_x = last_x, .last_y = -.5f, .cpu_exposure = 1,
        .output_width = pass.frame.width, .output_height = pass.frame.height, .inferred_layout = 1});
    Check(args && decoder.CommitIndirect(context, pass, resources, scratch.Get(), args), "engine conditional submission");
    return Read<std::array<uint16_t, 4>>(context, resources.outputs[0].Get()).front();
  };
  Check(submit(.25f) == std::array<uint16_t, 4>{0x3800, 0x3800, 0x3800, 0}, "valid GPU View writes SDK RGB");
  // Feed a consistent but out-of-range previous phase. Only the inferred
  // layout check rules out this view. The original synthetic CS writes alpha.
  const float previous = 1.5f / fields.width;
  std::memcpy(resources.view.data() + 126 * 16 + 8, &previous, sizeof(previous));
  fixture.Bind();
  Check(submit(.75f)[3] != 0, "unproven GPU View preserves the original temporal pass");
  CheckBindings(fixture);
  context->ClearState();
}

}  // namespace

int main(int argc, char** argv) try {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  const bool hardware = dx11_scene_test::CreateDevice(argc, argv, D3D11_CREATE_DEVICE_DEBUG, &device, &context);
  ComPtr<ID3D11InfoQueue> queue;
  Check(SUCCEEDED(device.As(&queue)), "debug messages");
  CheckDispatch(context.Get());
  CheckIndirect(context.Get());
  CheckSharedPermutation(context.Get());
  CheckUpsampling(context.Get());
  CheckViewRange(context.Get(), 136);
  CheckViewRange(context.Get(), 144);
  for (bool stencil : {false, true}) {
    CheckPacked(context.Get(), stencil);
    for (bool upscale : {false, true}) {
      CheckEngine(context.Get(), stencil, upscale);
    }
  }
  for (uint64_t i = 0; i < queue->GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    Check(SUCCEEDED(queue->GetMessage(i, nullptr, &size)), "message size");
    std::vector<std::byte> bytes(size);
    auto* message = reinterpret_cast<D3D11_MESSAGE*>(bytes.data());
    Check(SUCCEEDED(queue->GetMessage(i, message, &size)), "read debug message");
    Check(message->Severity > D3D11_MESSAGE_SEVERITY_WARNING, message->pDescription);
  }
  std::cout << (hardware ? "NATIVE_GPU" : "WARP") << " UE4 pass, constants, motion, depth, state and history write OK\n";
#if defined(NR_NEXUS_DEV_CONTROL)
  std::cout << "PASS scene-ue4-dx11 dev=1\n";
#else
  std::cout << "PASS scene-ue4-dx11 dev=0\n";
#endif
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
