/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <DirectXPackedVector.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "bridge/scene_source_dx11.hpp"
#include "dx11_scene_test_gpu.hpp"
#include "scene_camera_fixture.hpp"
#include "scene_ue4_fixture.hpp"
#include "sr/scene_dx11.hpp"
#include "temporal/scene_feed_dx11.hpp"

namespace {

using Microsoft::WRL::ComPtr;
namespace sr = renodx::addons::dlss5::sr;
namespace scene = sr::scene_dx11;
namespace discovery_gate = renodx::addons::dlss5::scene_feed;
namespace rate = renodx::addons::dlss5::output_framerate;
namespace engine = renodx::addons::dlss5::scene_feed::engine;

scene::ue4::test::Fixture fixture;
ComPtr<ID3D11Device> device;
sr::DispatchResult next_result = sr::DispatchResult::SUCCESS;
uintptr_t active = 0;
unsigned calls = 0, retires = 0;
uint32_t render_width = 32, render_height = 24;
bool reset = false, private_request = false, interrupt = false, unbind_exposure = false;
bool toggle_during_evaluate = false;
bool upstream_during_evaluate = false;
bool fg_during_evaluate = false;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

void CheckNativePair() {
  struct Camera {
    struct Constants {
      bool reset = false;
      float jitter_x = .25f, jitter_y = -.5f;
    };
    bool confirmed = true, pending_write = false;
    int64_t captured_ns = 15;
    uint64_t configuration = 2;
    std::optional<Constants> constants = Constants{};
  } camera;
  struct {
    bool dx11_full_sr_output = true, standalone_only = false;
    bool motion11 = true, depth11 = true, native_motion_source = true, native_depth_source = true;
    bool dx11_ordered_sr_output = true, dx11_ordered_motion = true, dx11_ordered_depth = true;
    uint32_t output_width = 32, output_height = 24;
    Camera* streamline_camera = nullptr;
    int64_t captured_ns = 20;
    uint64_t sr_configuration = 2;
    struct {
      uint32_t input_width = 16, input_height = 12;
      bool has_jitter = true, frame_reset = false;
      float jitter_x = .25f, jitter_y = -.5f, motion_scale_x = 16.f, motion_scale_y = 12.f;
    } contract;
  } candidate;
  using scene::PairCamera;
  const auto complete = [&](PairCamera required = PairCamera::NONE, bool nr = true, bool jittered = false) {
    return scene::CompletePair(candidate, 32, 24, true, nr, required, 10, jittered);
  };
  Check(complete() && !scene::CompletePair(candidate, 32, 24, false, true, PairCamera::NONE, 10)
        && !scene::CompletePair(candidate, 32, 25, true, true, PairCamera::NONE, 10), "single matching view and extent");
  Check(complete() && !complete(PairCamera::STREAMLINE), "an ordered pair does not prove a Streamline camera");
  candidate.contract.jitter_y = .51f;
  Check(complete() && complete(PairCamera::NONE, true, true), "shared motion has no XeFG-specific phase range");
  candidate.contract.jitter_y = -.5f;
  candidate.dx11_ordered_motion = false;
  Check(!complete(), "ordered motion unproven");
  candidate.dx11_ordered_motion = true;
  candidate.dx11_ordered_depth = false;
  Check(!complete(), "ordered depth unproven");
  candidate.dx11_ordered_sr_output = false;
  Check(complete(), "direct pair does not require ordered copies");
  candidate.depth11 = false;
  Check(!complete(), "missing depth");
  candidate.depth11 = true;
  Check(!complete(PairCamera::STREAMLINE) && complete(),
        "a direct game pair cannot substitute for an explicitly required camera");
  candidate.streamline_camera = &camera;
  Check(complete(PairCamera::STREAMLINE), "confirmed same-frame camera");
  camera.confirmed = false;
  Check(!complete(PairCamera::STREAMLINE), "unconfirmed camera");
  camera.confirmed = true;
  camera.pending_write = true;
  Check(!complete(PairCamera::STREAMLINE), "concurrent camera replacement");
  camera.pending_write = false;
  camera.captured_ns = 10;
  Check(!complete(PairCamera::STREAMLINE), "previous camera");
  camera.captured_ns = 15;
  camera.constants->jitter_x = 0;
  Check(!complete(PairCamera::STREAMLINE), "camera raster phase mismatch");
  candidate.contract.frame_reset = true;
  Check(!complete(), "discontinuous native history");
  candidate.contract.frame_reset = false;
  candidate.standalone_only = true;
  Check(!complete() && complete(PairCamera::NONE, false),
        "private FG guides cannot suppress NR discovery");
  candidate.standalone_only = false;
  candidate.contract.has_jitter = false;
  camera.constants->jitter_x = candidate.contract.jitter_x;
  Check(complete() && !complete(PairCamera::NONE, true, true) && !complete(PairCamera::STREAMLINE),
        "missing phase only blocks raw jittered motion or the Streamline camera");
  candidate.contract.has_jitter = true;
  candidate.contract.jitter_y = std::numeric_limits<float>::quiet_NaN();
  Check(complete() && !complete(PairCamera::NONE, true, true), "invalid jitter cannot normalize raw motion");
  candidate.contract.jitter_y = 0;
  candidate.contract.motion_scale_x = 0;
  Check(!complete(), "invalid motion scale");
}

void Retire(sr::Source source, uintptr_t id) noexcept {
  if (source == sr::Source::TEMPORAL && id == active) {
    active = 0;
    ++retires;
  }
}

sr::DispatchResult Evaluate(const sr::FrameDx11& frame) noexcept {
  ++calls;
  reset = frame.reset;
  private_request = frame.source == sr::Source::TEMPORAL && frame.context && (!active || frame.context == active)
      && frame.immediate == fixture.context.Get() && frame.render_width == render_width && frame.render_height == render_height
      && frame.output_width == fixture.pass.frame.width && frame.output_height == fixture.pass.frame.height
      && frame.frame_time_ms > 0
      && frame.mv_scale_x == render_width && frame.mv_scale_y == render_height && !frame.motion_jittered && frame.motion_low_res
      && frame.depth_inverted && frame.hdr && frame.auto_exposure && !frame.exposure.resource
      && frame.pre_exposure == (fixture.resources.constants_valid && !frame.discovered_motion ? (fixture.pass.frame.sequence % 2 ? .25f : .5f) : 1.f)
      && frame.game_mode == sr::GameMode::UNKNOWN && frame.color.resource && frame.motion.resource
      && frame.depth.resource && frame.output.resource;
  active = frame.context;
  for (auto* texture : {frame.color.resource, frame.motion.resource, frame.depth.resource, frame.output.resource}) {
    ComPtr<ID3D11Texture2D> texture2d;
    if (!texture || FAILED(texture->QueryInterface(IID_PPV_ARGS(&texture2d)))) return sr::DispatchResult::FAILED;
    D3D11_TEXTURE2D_DESC shape{};
    texture2d->GetDesc(&shape);
    const bool destination = texture == frame.output.resource;
    if (shape.Width != (destination ? frame.output_width : render_width)
        || shape.Height != (destination ? frame.output_height : render_height)) private_request = false;
    for (size_t i = 0; i < fixture.pass.input_count; ++i) {
      if (texture == fixture.resources.inputs[i].Get()) private_request = false;
    }
    if (texture == fixture.resources.outputs[0].Get()) private_request = false;
  }
  if (!private_request || next_result == sr::DispatchResult::BYPASS) return sr::DispatchResult::BYPASS;
  // An SDK rejection can arrive after writing its destination. Deliberately
  // write a distinct color even on failure to make a leaked write visible.
  ComPtr<ID3D11UnorderedAccessView> view;
  if (FAILED(device->CreateUnorderedAccessView(frame.output.resource, nullptr, &view))) return sr::DispatchResult::FAILED;
  const float red[]{1.f, 0.f, 0.f, 1.f};
  frame.immediate->ClearUnorderedAccessViewFloat(view.Get(), red);
  if (unbind_exposure) {
    ID3D11ShaderResourceView* empty = nullptr;
    frame.immediate->CSSetShaderResources(0, 1, &empty);
  }
  if (interrupt) scene::Reset();
  if (toggle_during_evaluate) {
    discovery_gate::SetEnabled(false);
    discovery_gate::SetEnabled(true);
  }
  if (upstream_during_evaluate) scene::ObserveUpstream(frame.immediate, sr::Source::NATIVE, fixture.resources.inputs[0].Get());
  if (fg_during_evaluate) rate::ObserveNativeOptions(9, 1, 1, 2);
  return next_result;
}

// Uses the same .25-depth triangle as the application path below. The
// active viewport occupies only the middle of mip one or the MSAA slice.
void CheckDepthSnapshots(ID3D11DeviceContext* context, ID3D11Texture2D* staging) {
  namespace feed = scene::feed;
  namespace graph = feed::discovery;
  D3D11_TEXTURE2D_DESC result{};
  staging->GetDesc(&result);
  const feed::Frame frame{.sequence = 1, .epoch = 1, .width = result.Width, .height = result.Height};
  const auto active = graph::policy::RegionOf(frame.width * .25f, frame.height * .25f,
                                              frame.width * .5f, frame.height * .5f, frame.width, frame.height, true);
  Check(active.part && active.x && active.y, "selected viewport in a larger target");
  const D3D11_VIEWPORT viewport{.TopLeftX = float(active.x), .TopLeftY = float(active.y),
                                .Width = float(active.width), .Height = float(active.height), .MaxDepth = 1};
  context->RSSetViewports(1, &viewport);
  for (const UINT samples : {1u, 4u}) {
    const bool ms = samples > 1;
    const UINT mip = ms ? 0u : 1u;
    D3D11_TEXTURE2D_DESC desc{.Width = frame.width << mip, .Height = frame.height << mip,
                              .MipLevels = mip + 1, .ArraySize = 2, .Format = DXGI_FORMAT_D32_FLOAT,
                              .SampleDesc = {samples, 0}, .BindFlags = D3D11_BIND_DEPTH_STENCIL};
    ComPtr<ID3D11Texture2D> source;
    ComPtr<ID3D11DepthStencilView> view;
    D3D11_DEPTH_STENCIL_VIEW_DESC plane{.Format = desc.Format,
        .ViewDimension = ms ? D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY : D3D11_DSV_DIMENSION_TEXTURE2DARRAY};
    if (ms) {
      plane.Texture2DMSArray = {1, 1};
    } else {
      plane.Texture2DArray = {mip, 1, 1};
    }
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &source))
          && SUCCEEDED(device->CreateDepthStencilView(source.Get(), &plane, &view)), "single-slice depth target");
    graph::ViewReader reader;
    feed::Surface surface;
    ComPtr<ID3D11Texture2D> retained;
    Check(reader.Read<D3D11_DEPTH_STENCIL_VIEW_DESC>(view.Get(), D3D11_DSV_DIMENSION_TEXTURE2D,
                                                      frame, 0, &surface, &retained)
          && surface.subresource == D3D11CalcSubresource(mip, 1, desc.MipLevels)
          && surface.width == frame.width && surface.height == frame.height
          && surface.id != feed::internal::SurfaceId(source.Get()), "DSV selects one distinct subresource");
    const graph::policy::DepthUse use{surface.id, graph::policy::kMinSceneDraws, active.width, active.height};
    graph::DepthSource capture;
    for (bool reversed : {false, true}) {
      const float far_z = reversed ? 0.f : 1.f;
      D3D11_DEPTH_STENCIL_DESC test = CD3D11_DEPTH_STENCIL_DESC(D3D11_DEFAULT);
      test.DepthFunc = reversed ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS_EQUAL;
      ComPtr<ID3D11DepthStencilState> state;
      Check(SUCCEEDED(device->CreateDepthStencilState(&test, &state)), "snapshot depth test");
      context->OMSetDepthStencilState(state.Get(), 0);
      context->ClearDepthStencilView(view.Get(), D3D11_CLEAR_DEPTH, far_z, 0);
      context->OMSetRenderTargets(0, nullptr, view.Get());
      // Only the last sample is covered. Reading sample zero would give far Z.
      context->OMSetBlendState(nullptr, nullptr, 1u << (samples - 1));
      context->Draw(3, 0);
      context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
      context->OMSetRenderTargets(0, nullptr, nullptr);
      capture.Begin(true);
      capture.Bind(surface, retained, frame);
      capture.Draw(surface, use.draws, reversed, true, active);
      const D3D11_QUERY_DESC query{D3D11_QUERY_OCCLUSION_PREDICATE};
      ComPtr<ID3D11Predicate> predicate, restored;
      Check(SUCCEEDED(device->CreatePredicate(&query, &predicate)), "snapshot predicate");
      context->Begin(predicate.Get());
      context->End(predicate.Get());
      context->SetPredication(predicate.Get(), FALSE);
      capture.Overwrite(context, surface.id, nullptr, true);
      BOOL expected = TRUE;
      context->GetPredication(&restored, &expected);
      context->SetPredication(nullptr, FALSE);
      Check(restored == predicate && !expected, "restore predicate after pre-discard snapshot");
      context->ClearDepthStencilView(view.Get(), D3D11_CLEAR_DEPTH, far_z, 0);
      capture.Draw(surface, 1, !reversed, true, active);
      // Valid current pre-discard snapshots remain usable if the graph
      // cannot link this depth to an explicit color edge. Keep the directly
      // linked variants and exercise the upstream picker on the same data.
      const auto linked = (samples == 1 && !reversed ? 0 : surface.id);
      Check(capture.Finish(context, &use, 1, linked) == surface.id
            && capture.image.reversed == reversed && capture.image.samples.Count == samples
            && feed::MotionAudit::DecodeDepth(context, capture.image, frame.width, frame.height),
            "a smaller second segment retains the selected slice and its depth convention");
      context->CopyResource(staging, capture.image.normalized.Get());
      D3D11_MAPPED_SUBRESOURCE mapped{};
      Check(SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)), "read pre-discard output");
      const auto* last = reinterpret_cast<const float*>(static_cast<const uint8_t*>(mapped.pData)
                                                         + (frame.height - 1) * mapped.RowPitch);
      const float z = reversed ? .25f : .75f;
      const bool correct = *static_cast<const float*>(mapped.pData) == z && last[frame.width - 1] == z;
      context->Unmap(staging, 0);
      Check(correct, "active rect mapped to both output corners with nearest MSAA depth");
      if (ms) {
        graph::DepthSource::VertexCamera pose;
        capture.image.camera.world_to_clip = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1.1, -.9, 0, 0, 1, 0};
        pose.history.previous = capture.image.camera;
        pose.history.sequence = 1;
        capture.image.camera.world_to_clip[3] = .01;
        Check(feed::MotionAudit::DecodeDepth(context, capture.image, frame.width, frame.height, &pose, 2)
              && pose.published == 2 && pose.motion && pose.coverage, "a depth-only resolve leaves the camera available");
      }
    }
  }
}

void CheckIndependentDepth(ID3D11DeviceContext* context) {
  namespace feed = scene::feed;
  namespace graph = feed::discovery;
  constexpr UINT WIDTH = 320, HEIGHT = 192;
  constexpr uint64_t EPOCH = 701;
  scene::Reset();
  context->ClearState();
  feed::SetObserver(scene::OnPass);
  D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                            .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
                            .BindFlags = D3D11_BIND_RENDER_TARGET};
  ComPtr<ID3D11Texture2D> color, other, depth, staging;
  ComPtr<ID3D11RenderTargetView> target;
  ComPtr<ID3D11DepthStencilView> dsv;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &color))
        && SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &other))
        && SUCCEEDED(device->CreateRenderTargetView(color.Get(), nullptr, &target)), "displayed color");
  desc.Format = DXGI_FORMAT_D32_FLOAT;
  desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &depth))
        && SUCCEEDED(device->CreateDepthStencilView(depth.Get(), nullptr, &dsv)), "non-sampleable DSV");
  desc.Format = DXGI_FORMAT_R32_FLOAT;
  desc.BindFlags = 0;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "depth result staging");
  constexpr char PROGRAM[] = R"(
    float4 VS(uint i : SV_VertexID) : SV_Position {
      float2 uv = float2((i << 1) & 2, i & 2);
      return float4(uv * float2(2, -2) + float2(-1, 1), .25, 1);
    }
    // Express RGBA8 code values rather than testing a driver-specific UNORM tie.
    float4 PS() : SV_Target { return float4(128.0 / 255.0, 64.0 / 255.0, 0, 1); }
  )";
  ComPtr<ID3DBlob> vs, ps;
  ComPtr<ID3D11VertexShader> vertex;
  ComPtr<ID3D11PixelShader> pixel;
  Check(SUCCEEDED(D3DCompile(PROGRAM, sizeof(PROGRAM) - 1, nullptr, nullptr, nullptr, "VS", "vs_5_0", 0, 0, &vs, nullptr))
        && SUCCEEDED(D3DCompile(PROGRAM, sizeof(PROGRAM) - 1, nullptr, nullptr, nullptr, "PS", "ps_5_0", 0, 0, &ps, nullptr))
        && SUCCEEDED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex))
        && SUCCEEDED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel)), "geometry pipeline");
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(vertex.Get(), nullptr, 0);
  context->PSSetShader(pixel.Get(), nullptr, 0);
  {
    // Reuse a real game draw. The first MRT is history written by the
    // application and the second is the displayed picture selected by graph.
    feed::Pass pass{.frame = {.sequence = 1, .epoch = EPOCH, .width = WIDTH, .height = HEIGHT},
                    .input_count = 1, .output_count = 2,
                    .graph = {.color = 0, .output = 1}, .draw = {.count = 3}};
    feed::Resources images;
    auto& picture = images.inputs[0];
    D3D11_TEXTURE2D_DESC shape{
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0},
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11RenderTargetView> result, screen;
    Check(SUCCEEDED(device->CreateTexture2D(&shape, nullptr, &picture))
          && SUCCEEDED(device->CreateRenderTargetView(picture.Get(), nullptr, &result))
          && SUCCEEDED(device->CreateRenderTargetView(other.Get(), nullptr, &screen)), "MRT screen and SDK result");
    const float red[]{1, 0, 0, 1}, black[]{0, 0, 0, 1};
    context->ClearRenderTargetView(result.Get(), red);
    context->ClearRenderTargetView(target.Get(), black);
    context->ClearRenderTargetView(screen.Get(), black);
    pass.inputs[0] = {.id = 1, .width = WIDTH, .height = HEIGHT, .format = shape.Format};
    pass.outputs[0] = {.id = 2, .width = WIDTH, .height = HEIGHT, .format = DXGI_FORMAT_R8G8B8A8_UNORM};
    pass.outputs[1] = {.id = 3, .slot = 1, .width = WIDTH, .height = HEIGHT, .format = DXGI_FORMAT_R8G8B8A8_UNORM};
    images.outputs[0] = color;
    images.outputs[1] = other;
    ID3D11RenderTargetView* targets[]{target.Get(), screen.Get()};
    context->OMSetRenderTargets(2, targets, nullptr);
    const D3D11_VIEWPORT viewport{.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1};
    context->RSSetViewports(1, &viewport);
    scene::internal::TemporalPicture edit;
    Check(edit.Prepare(context, pass, images, WIDTH, HEIGHT)
          && edit.Commit(context, pass, images, edit.input.Get()), "commit selected MRT using private float input");
    context->OMSetRenderTargets(0, nullptr, nullptr);
    shape.Width = shape.Height = 1;
    shape.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    shape.Usage = D3D11_USAGE_STAGING;
    shape.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    shape.BindFlags = 0;
    ComPtr<ID3D11Texture2D> sample;
    Check(SUCCEEDED(device->CreateTexture2D(&shape, nullptr, &sample)), "MRT staging");
    const auto pixel_at = [&](ID3D11Texture2D* texture) {
      const D3D11_BOX box{0, 0, 0, 1, 1, 1};
      context->CopySubresourceRegion(sample.Get(), 0, 0, 0, 0, texture, 0, &box);
      D3D11_MAPPED_SUBRESOURCE map{};
      Check(SUCCEEDED(context->Map(sample.Get(), 0, D3D11_MAP_READ, 0, &map)), "MRT pixel");
      uint32_t value = 0;
      std::memcpy(&value, map.pData, sizeof(value));
      context->Unmap(sample.Get(), 0);
      return value;
    };
    const uint32_t original_pixel = pixel_at(color.Get()), selected_pixel = pixel_at(other.Get());
    if (original_pixel != 0xff004080u || selected_pixel != 0xff0000ffu) {
      std::printf("MRT pixels: original=%08x selected=%08x\n", original_pixel, selected_pixel);
    }
    Check(original_pixel == 0xff004080u && selected_pixel == 0xff0000ffu,
          "original auxiliary retained and selected picture converted");
    // The game reads green from a smaller texture; DLSS produced red.
    // A resample must actually sample the red image and restore t3. The
    // corner draw must run with green and keep it in the secondary MRT.
    constexpr char STRETCH[] = R"(
      Texture2D<float4> image : register(t3);
      void main(out float4 shown : SV_Target0, out float4 other : SV_Target1) {
        shown = other = image.Load(int3(0,0,0));
      })";
    ComPtr<ID3DBlob> copy;
    ComPtr<ID3D11PixelShader> read;
    ComPtr<ID3D11Texture2D> reduced;
    ComPtr<ID3D11ShaderResourceView> binding;
    const UINT green = 0xff00ff00;
    const D3D11_SUBRESOURCE_DATA data{&green, sizeof(green), 0};
    shape.Usage = D3D11_USAGE_DEFAULT;
    shape.CPUAccessFlags = 0;
    shape.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    Check(SUCCEEDED(D3DCompile(STRETCH, sizeof(STRETCH) - 1, nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &copy, nullptr))
          && SUCCEEDED(device->CreatePixelShader(copy->GetBufferPointer(), copy->GetBufferSize(), nullptr, &read))
          && SUCCEEDED(device->CreateTexture2D(&shape, &data, &reduced))
          && SUCCEEDED(device->CreateShaderResourceView(reduced.Get(), nullptr, &binding)), "game stretch resources");
    context->PSSetShader(read.Get(), nullptr, 0);
    context->PSSetShaderResources(3, 1, binding.GetAddressOf());
    auto later = pass;
    later.inputs[0] = {.id = 4, .slot = 3, .width = 1, .height = 1, .format = shape.Format};
    later.graph.stretch_input = 0;
    for (const auto kind : {feed::Stretch::RESAMPLE, feed::Stretch::CORNER}) {
      later.graph.stretch = kind;
      context->ClearRenderTargetView(target.Get(), black);
      context->ClearRenderTargetView(screen.Get(), black);
      context->OMSetRenderTargets(2, targets, nullptr);
      Check(edit.Commit(context, later, images, edit.input.Get()), "late image handoff");
      context->OMSetRenderTargets(0, nullptr, nullptr);
      ComPtr<ID3D11ShaderResourceView> after;
      context->PSGetShaderResources(3, 1, &after);
      Check(after == binding && pixel_at(color.Get()) == 0xff0000ff
            && pixel_at(other.Get()) == (kind == feed::Stretch::RESAMPLE ? 0xff0000ffu : green),
            "stretch image, auxiliary output and binding restored");
    }
    ID3D11ShaderResourceView* empty = nullptr;
    context->PSSetShaderResources(3, 1, &empty);
    context->PSSetShader(pixel.Get(), nullptr, 0);
    // A known sRGB pass must be measured on the original history before
    // it can be replaced. Deliberately present dissimilar luminance tiles.
    std::vector<uint32_t> stored(WIDTH * HEIGHT);
    std::vector<uint16_t> decoded(WIDTH * HEIGHT * 4);
    for (UINT i = 0; i < WIDTH * HEIGHT; ++i) {
      const UINT v = (i % WIDTH < WIDTH / 2 ? 96 : 184);
      stored[i] = 0xff000000u | v * 0x010101u;
      for (UINT c = 0; c < 3; ++c) {
        decoded[i * 4 + c] = DirectX::PackedVector::XMConvertFloatToHalf(graph::policy::SrgbDecode(v / 255.f));
      }
    }
    context->UpdateSubresource(color.Get(), 0, nullptr, stored.data(), WIDTH * 4, 0);
    context->UpdateSubresource(picture.Get(), 0, nullptr, decoded.data(), WIDTH * 8, 0);
    pass.inputs[1] = pass.inputs[0];
    pass.inputs[0] = pass.outputs[0];
    pass.input_count = 2;
    pass.outputs[1].format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    images.inputs[1] = picture;
    images.inputs[0] = color;
    for (UINT i = 1; i <= 6; ++i) {
      pass.frame.sequence = i;
      pass.inputs[1].id = pass.outputs[1].id++;
      edit.tone.Observe(context, pass, images);
      pixel_at(color.Get());
    }
    Check(edit.tone.proof.Tone() == graph::policy::PassTone::eDecoded, "typed sRGB history learned");
  }
  CheckDepthSnapshots(context, staging.Get());
  for (bool clear_in_list : {false, true}) {
    // D3D11 forbids deferred contexts on a single-threaded device; the
    // ordinary fixture still covers actual deferred command lists.
    if (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) break;
    // Replay the same native command list twice. Before either execution
    // the immediate DSV is empty, as it is afterwards in the clear case.
    feed::Reset(context);
    ComPtr<ID3D11DeviceContext> deferred;
    Check(SUCCEEDED(device->CreateDeferredContext(0, &deferred)), "record a depth-only command list");
    graph::DepthList recording, finished;
    recording.frame = {.sequence = 1, .epoch = EPOCH, .width = WIDTH, .height = HEIGHT};
    recording.generation = discovery_gate::Generation();
    deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    deferred->VSSetShader(vertex.Get(), nullptr, 0);
    deferred->PSSetShader(pixel.Get(), nullptr, 0);
    const D3D11_VIEWPORT viewport{.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1};
    deferred->RSSetViewports(1, &viewport);
    constexpr float FAR_Z = 1;
    recording.Clear(deferred.Get(), dsv.Get(), &FAR_Z);
    deferred->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, FAR_Z, 0);
    deferred->OMSetRenderTargets(1, target.GetAddressOf(), dsv.Get());
    for (UINT i = 0; i < graph::policy::kMinSceneDraws; ++i) {
      recording.Draw(deferred.Get());
      deferred->Draw(3, 0);
    }
    if (clear_in_list) {
      recording.Clear(deferred.Get(), dsv.Get(), &FAR_Z);
      deferred->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, FAR_Z, 0);
    }
    ComPtr<ID3D11CommandList> commands;
    Check(SUCCEEDED(deferred->FinishCommandList(FALSE, &commands)), "finish depth commands");
    recording.Finish(finished);
    Check(recording.notes.empty() && finished.closed && finished.notes.size() == (clear_in_list ? 3 : 2)
          && finished.notes[1].draws == graph::policy::kMinSceneDraws
          && bool(finished.notes.back().charge) == clear_in_list, "coalesced draws save only before an in-list clear");
    if (clear_in_list) {
      const auto bytes = graph::DepthList::allocated.load();
      recording.generation = finished.generation;
      recording.Executing(deferred.Get(), finished);
      deferred->ExecuteCommandList(commands.Get(), FALSE);
      Check(SUCCEEDED(deferred->FinishCommandList(FALSE, commands.ReleaseAndGetAddressOf())), "finish nested depth commands");
      finished.Reset();
      recording.Finish(finished);
      Check(finished.notes.size() == 3 && bytes && graph::DepthList::allocated.load() == bytes,
            "nested replay keeps one snapshot after the child is released");
    }
    for (UINT replay = 0; replay < 2; ++replay) {
      feed::OnPresent(context, replay, WIDTH, HEIGHT, true, EPOCH, color.Get(), true, feed::MotionFamily::eNone, true);
      context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, FAR_Z, 0);
      graph::NoteCommand(context, reshade::api::indirect_command::unknown, true, &finished);
      context->ExecuteCommandList(commands.Get(), TRUE);
      const auto proof = feed::FinishGraph(context, replay + 1, EPOCH, WIDTH, HEIGHT, color.Get());
      Check(proof.independent_depth == feed::internal::SurfaceId(depth.Get()), "executed list owns the displayed scene depth");
      auto& image = graph::window.tracker->depth_source.image;
      Check((!clear_in_list || image.copy == finished.notes.back().texture)
            && feed::MotionAudit::DecodeDepth(context, image), "read deferred depth without another pre-clear copy");
      context->CopyResource(staging.Get(), image.normalized.Get());
      D3D11_MAPPED_SUBRESOURCE mapped{};
      Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "map recorded depth");
      const float z = *static_cast<const float*>(mapped.pData);
      context->Unmap(staging.Get(), 0);
      Check(z == .75f, "the deferred draw survives the clear and the list can execute again");
    }
  }
  feed::Reset(context);
  Check(!graph::DepthList::allocated.load(), "retire command list depth saves");
  const auto baseline = scene::Snapshot();
  enum class Mode { REVERSED, NORMAL, PRECLEAR, DISABLED, LOAD, UNKNOWN, NO_WRITES, OTHER_OUTPUT, PARTIAL, CONFLICT, OPPOSITE };
  uint64_t sequence = 0;
  graph::DisplayProof stale;
  const auto draw_view = [&](Mode mode) {
    const bool reversed = mode != Mode::NORMAL;
    const float far_depth = reversed ? 0.f : 1.f;
    const auto clear = [&](float value, bool recognized) {
      graph::Transfer(context, depth.Get(), nullptr, graph::graph::Kind::Clear, recognized ? &value : nullptr);
      context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, value, 0);
    };
    if (mode != Mode::LOAD) clear(far_depth, mode != Mode::UNKNOWN);
    D3D11_DEPTH_STENCIL_DESC state = CD3D11_DEPTH_STENCIL_DESC(D3D11_DEFAULT);
    state.DepthEnable = TRUE;
    state.DepthWriteMask = mode == Mode::NO_WRITES ? D3D11_DEPTH_WRITE_MASK_ZERO : D3D11_DEPTH_WRITE_MASK_ALL;
    state.DepthFunc = mode == Mode::UNKNOWN ? D3D11_COMPARISON_ALWAYS
        : reversed && mode != Mode::OPPOSITE ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS_EQUAL;
    ComPtr<ID3D11DepthStencilState> test;
    Check(SUCCEEDED(device->CreateDepthStencilState(&state, &test)), "depth write policy");
    context->OMSetDepthStencilState(test.Get(), 0);
    context->OMSetRenderTargets(1, target.GetAddressOf(), dsv.Get());
    const D3D11_VIEWPORT viewport{.Width = float(mode == Mode::PARTIAL ? WIDTH / 2 : WIDTH),
                                   .Height = float(HEIGHT), .MaxDepth = 1};
    context->RSSetViewports(1, &viewport);
    for (UINT draw = 0; draw < graph::policy::kMinSceneDraws; ++draw) {
      graph::GeometryDraw(context);
      context->DrawInstanced(3, 2, 0, 0);
    }
    context->OMSetRenderTargets(0, nullptr, nullptr);
    if (mode == Mode::PRECLEAR) clear(far_depth, true);
    if (mode == Mode::CONFLICT) clear(1.f - far_depth, true);
    // No clear or comparison identified the UNKNOWN plane. MFG Unlocker
    // sends the raw sample through the forward decoder in this case.
    return mode != Mode::UNKNOWN && reversed;
  };
  for (auto mode : {Mode::REVERSED, Mode::NORMAL, Mode::PRECLEAR, Mode::DISABLED, Mode::LOAD, Mode::UNKNOWN, Mode::NO_WRITES,
                    Mode::OTHER_OUTPUT, Mode::PARTIAL, Mode::CONFLICT, Mode::OPPOSITE, Mode::REVERSED}) {
    scene::OnPresent(context, sequence, EPOCH, true, false, nullptr, nullptr);
    feed::OnPresent(context, sequence, WIDTH, HEIGHT, true, EPOCH, color.Get(), true, feed::MotionFamily::eNone,
                    mode != Mode::DISABLED);
    ++sequence;
    const bool reversed = draw_view(mode);
    ComPtr<ID3D11Texture2D> early;
    if (mode == Mode::NORMAL || mode == Mode::PRECLEAR) {
      graph::window.Flush();
      auto& source = graph::window.tracker->depth_source;
      const auto id = feed::internal::SurfaceId(depth.Get());
      Check(!source.AtTemporalPass(context, id + 1) && source.AtTemporalPass(context, 0) == id
            && feed::MotionAudit::DecodeDepth(context, source.image, WIDTH, HEIGHT), "active or saved DSV at TAA");
      early = source.image.normalized;
    }
    const auto proof = feed::FinishGraph(context, sequence, EPOCH, WIDTH, HEIGHT,
                                         mode == Mode::OTHER_OUTPUT ? other.Get() : color.Get());
    const auto status = scene::QualifyDisplay(context, sequence, EPOCH, {}, proof);
    std::optional<scene::ue4::Fields> fields;
    Check(!proof.confirmed && status != scene::DisplayStatus::READY
          && !scene::TemporalActivity(context, sequence, EPOCH, {}) && !scene::CompleteDepth(context, stale, fields),
          "depth evidence cannot authorize TAA or replay a previous view");
    const bool eligible = mode == Mode::REVERSED || mode == Mode::NORMAL || mode == Mode::PRECLEAR || mode == Mode::LOAD
        || mode == Mode::UNKNOWN || mode == Mode::CONFLICT;
    if (early) Check(graph::window.tracker->depth_source.image.decoded, "unchanged depth is already decoded");
    const bool received = scene::CompleteDepth(context, proof, fields);
    if (early) Check(fields && fields->depth == early, "TAA and Present share one private DSV");
    if (received != eligible || fields.has_value() != eligible) {
      const auto* tracker = graph::window.tracker.get();
      std::fprintf(stderr, "depth mismatch mode=%d frame=%llu enabled=%d view=%llu winner=%llu candidates=%u "
                           "copied=%llu status=%d received=%d\n",
                   int(mode), sequence, tracker && tracker->depth_source.enabled, graph::window.bindings.depth.id,
                   tracker ? tracker->scene.last.depth.Winner() : 0, tracker ? tracker->candidates : 0,
                   proof.independent_depth, int(status), received);
    }
    Check(received == eligible && fields.has_value() == eligible,
          "a valid depth survives an unknown convention or a different subsequent clear");
    if (!eligible) continue;
    if (mode == Mode::NORMAL) {
      std::optional<scene::ue4::Fields> motion{std::in_place};
      motion->frame = proof.frame;
      motion->width = WIDTH / 2;
      motion->height = HEIGHT / 2;
      motion->motion = color;
      motion->depth_id = proof.independent_depth + 1;
      Check(!scene::CompleteDepth(context, proof, motion), "a different observed depth conflicts");
      motion->depth_id = 0;
      Check(scene::CompleteDepth(context, proof, motion) && motion->depth == fields->depth && motion->motion == color
            && motion->width == WIDTH / 2 && motion->height == HEIGHT / 2,
            "an independently displayed D fills only the missing field without another temporal proof");
    }
    stale = proof;
    Check(fields->frame.sequence == sequence && fields->frame.epoch == EPOCH && fields->width == WIDTH
          && fields->height == HEIGHT && fields->depth_id == feed::internal::SurfaceId(depth.Get())
          && fields->depth && !fields->motion && !fields->jitter_known && !fields->camera_known && !fields->shader_generation
          && !scene::CompleteDepth(context, proof, fields), "depth-only fields and existing-source priority");
    context->CopyResource(staging.Get(), fields->depth.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "depth completion");
    const auto* row = reinterpret_cast<const float*>(static_cast<const uint8_t*>(mapped.pData) + HEIGHT / 2 * mapped.RowPitch);
    const float sampled = row[WIDTH / 2];
    context->Unmap(staging.Get(), 0);
    Check(sampled == (reversed ? .25f : .75f), "the private reversed-Z image retains the drawn segment");
  }
  const auto after = scene::Snapshot();
  Check(after.attempts == baseline.attempts && after.matches == baseline.matches
        && after.depth_deliveries == baseline.depth_deliveries + 8, "independent depth did not evaluate SR");

  // Unity's marker precedes the interface. Confirm the output only
  // at Present, after the game has had a chance to reuse both textures.
  {
    constexpr uintptr_t OWNER = 184;
    auto shape = desc;
    shape.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ComPtr<ID3D11Texture2D> layer;
    Check(SUCCEEDED(device->CreateTexture2D(&shape, nullptr, &layer)), "Unity layer staging");
    for (UINT path = 0; path < 5; ++path) {
      const bool layer_only = path == 1;
      scene::OnPresent(context, sequence, EPOCH, !layer_only, false, nullptr, nullptr);
      feed::OnPresent(context, sequence, WIDTH, HEIGHT, !layer_only, EPOCH, color.Get(), !layer_only,
                      feed::MotionFamily::eUnityBuiltIn, !layer_only, 0, nullptr, {OWNER, false, true});
      ++sequence;
      draw_view(Mode::NORMAL);
      feed::UnityScene(OWNER + 1, sequence - 1);
      feed::UnityScene(OWNER, sequence - 2);
      Check(!graph::window.tracker->unity->seen, "a peer event or a stale marker cannot capture this draw");
      if (path != 2) feed::UnityScene(OWNER, sequence - 1);
      if (path == 4) graph::Transfer(context, color.Get(), nullptr, graph::graph::Kind::Clear);
      const float overlay[]{1.f, 0.f, 0.f, 1.f};
      context->ClearRenderTargetView(target.Get(), overlay);
      context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
      const auto proof = feed::FinishGraph(context, sequence, EPOCH, WIDTH, HEIGHT,
                                            path == 3 ? other.Get() : color.Get());
      Check(!!proof.before_ui == (path < 2) && !proof.confirmed && !proof.unity_motion,
            "Unity marker preserves only the current displayed layer");
      if (path >= 2) continue;
      Check(proof.before_ui != color && !graph::window.tracker->unity->last.texture,
            "a private scene copy releases the game target");
      context->CopyResource(layer.Get(), proof.before_ui.Get());
      D3D11_MAPPED_SUBRESOURCE read{};
      Check(SUCCEEDED(context->Map(layer.Get(), 0, D3D11_MAP_READ, 0, &read)), "read the Unity layer");
      const auto pixel_rgba = *static_cast<const uint32_t*>(read.pData);
      context->Unmap(layer.Get(), 0);
      Check(pixel_rgba == 0xff004080u, "scene color precedes the overlay");
      if (layer_only) {
        Check(!proof.independent_depth, "a layer-only request needs no M or D");
        continue;
      }
      std::optional<scene::ue4::Fields> captured;
      Check(scene::CompleteDepth(context, proof, captured), "Unity D is independent of M");
      context->CopyResource(staging.Get(), captured->depth.Get());
      Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &read)), "read the Unity depth");
      const auto z = *static_cast<const float*>(read.pData);
      context->Unmap(staging.Get(), 0);
      Check(z == .75f, "depth survives an unannounced post-camera clear");
    }
    feed::Reset(context);
    scene::Reset();
  }

  // The in-process path uses the same selected draw and depth conversion
  // as Bridge, but its reference is the preceding application frame.
  {
    namespace api = reshade::api;
    constexpr float focal = float(HEIGHT) / WIDTH;
    std::array<float, 32> matrices{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
                                   focal, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1.1f, -.9f, 0, 0, 1, 0};
    ComPtr<ID3D11Buffer> constant;
    D3D11_BUFFER_DESC cb_desc{.ByteWidth = sizeof(matrices), .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    Check(SUCCEEDED(device->CreateBuffer(&cb_desc, nullptr, &constant)), "local camera constants");
    context->VSSetConstantBuffers(1, 1, constant.GetAddressOf());
    const api::resource cb{reinterpret_cast<uintptr_t>(constant.Get())};
    const api::resource_desc buffer{sizeof(matrices), api::memory_heap::gpu_only, api::resource_usage::constant_buffer};
    auto readback = desc;
    readback.Format = DXGI_FORMAT_R16G16_FLOAT;
    ComPtr<ID3D11Texture2D> vectors;
    Check(SUCCEEDED(device->CreateTexture2D(&readback, nullptr, &vectors)), "reprojected motion readback");
    for (UINT n = 0; n < 7; ++n) {
      const bool armed = n != 5;
      scene::OnPresent(context, sequence, EPOCH, true, false, nullptr, nullptr);
      feed::OnPresent(context, sequence, WIDTH, HEIGHT, true, EPOCH, color.Get(), true, feed::MotionFamily::eNone,
                      true, armed ? reinterpret_cast<uintptr_t>(device.Get()) : 0);
      ++sequence;
      auto* vertex_camera = graph::window.tracker->depth_source.vertex.get();
      Check((vertex_camera != nullptr) == armed, "no VS observations after the motion request retires");
      // A projection at the origin with no rotation cannot identify the scene camera.
      matrices[3] = 2.f + .125f * n;
      context->UpdateSubresource(constant.Get(), 0, nullptr, matrices.data(), 0, 0);
      if (vertex_camera) {
        if (!vertex_camera->buffers.Known(cb)) vertex_camera->buffers.Init(cb, buffer, nullptr);
        vertex_camera->buffers.Update(cb, 0, sizeof(matrices), matrices.data(), &vertex_camera->draws);
      }
      draw_view(Mode::NORMAL);
      const auto proof = feed::FinishGraph(context, sequence, EPOCH, WIDTH, HEIGHT, color.Get());
      std::optional<scene::ue4::Fields> fields;
      if (n == 2) {
        auto& supplied = fields.emplace();
        supplied.frame = proof.frame;
        supplied.motion = color;
        supplied.discovered_motion = true;
      }
      bool reconstructed = false;
      Check(scene::CompleteDepth(context, proof, fields, nullptr, false, false, &reconstructed)
            && fields && fields->depth && reconstructed == (n == 1 || n == 4),
            "missing, competing or nonadjacent poses keep the depth plane");
      if (n == 2) {
        Check(fields->motion == color && fields->discovered_motion, "the game retains its own motion");
      } else if (!reconstructed) {
        Check(!fields->motion && !fields->coverage, "no stale motion after a source or demand gap");
      } else {
        Check(fields->motion && fields->coverage && !fields->discovered_motion && !fields->jitter_known,
              "camera reconstruction does not claim native velocity or raster jitter");
        context->CopyResource(vectors.Get(), fields->motion.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        Check(SUCCEEDED(context->Map(vectors.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "read local UVs");
        const auto* uv = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(mapped.pData)
                                                         + HEIGHT / 2 * mapped.RowPitch) + WIDTH;
        const float dx = DirectX::PackedVector::XMConvertHalfToFloat(uv[0]);
        const float dy = DirectX::PackedVector::XMConvertHalfToFloat(uv[1]);
        context->Unmap(vectors.Get(), 0);
        const float expected = -.125f * focal * (1.1f - .25f) / (.9f * 2.f);
        Check(std::abs(dx - expected) < 1.e-4f && std::abs(dy) < 1.e-5f,
              "previous minus current, forward Z mirrored exactly once");
      }
    }
    ID3D11Buffer* empty = nullptr;
    context->VSSetConstantBuffers(1, 1, &empty);
    feed::Reset(context);
    scene::Reset();
  }

  namespace bridge = renodx::addons::dlss5::bridge::scene11;
  const auto present = [&](bool motion, bool need_depth, [[maybe_unused]] uint32_t draws = graph::policy::kMinSceneDraws,
                           [[maybe_unused]] bool isolated = false, ID3D11Texture2D* available = nullptr) {
    bridge::Interval frame(context, color.Get());
    auto fields = frame.Take(color.Get(), nullptr, EPOCH, ++sequence, motion, need_depth, motion && need_depth, false, {available});
#if defined(NR_NEXUS_DEV_CONTROL)
    if (fields) {
      const auto& trace = frame.trace;
      Check(trace.observation && trace.matched && trace.depth.picked && trace.depth.copied
            && (isolated ? !trace.depth.visible && trace.depth.targets == 1
                         : trace.depth.visible || std::string_view(trace.reason) == "unreadable_pass")
            && !trace.depth.invalid && trace.depth.draws == draws,
            "Bridge D diagnostic describes the completed interval");
    }
#endif
    return fields;
  };
  Check(!present(false, true), "arm depth-only Bridge observation");
  // CPU-uploaded color and a separate depth pass, as in the DX11 source
  // fixture. The application may unbind the DSV before Present.
  const std::vector<uint32_t> pixels(WIDTH * HEIGHT, 0xff002244u);
  const auto upload = [&] { context->UpdateSubresource(color.Get(), 0, nullptr, pixels.data(), WIDTH * 4, 0); };
  const auto single = [&](ID3D11DepthStencilView* view, ID3D11RenderTargetView* rtv = nullptr) {
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    const float far_depth = 1.f;
    graph::Transfer(context, resource.Get(), nullptr, graph::graph::Kind::Clear, &far_depth);
    context->ClearDepthStencilView(view, D3D11_CLEAR_DEPTH, far_depth, 0);
    context->OMSetRenderTargets(rtv ? 1u : 0u, rtv ? &rtv : nullptr, view);
    context->OMSetDepthStencilState(nullptr, 0);
    context->PSSetShader(rtv ? pixel.Get() : nullptr, nullptr, 0);
    const D3D11_VIEWPORT viewport{.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1};
    context->RSSetViewports(1, &viewport);
    graph::window.dirty.store(graph::Window::ALL);
    graph::GeometryDraw(context);
    context->DrawInstanced(3, 2, 0, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->PSSetShader(pixel.Get(), nullptr, 0);
  };
  upload();
  single(dsv.Get());
  ComPtr<ID3D11Buffer> bound;
  const D3D11_BUFFER_DESC constant_desc{.ByteWidth = 128, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
  Check(SUCCEEDED(device->CreateBuffer(&constant_desc, nullptr, &bound)), "persistent VS binding");
  context->VSSetConstantBuffers(1, 1, bound.GetAddressOf());
  const auto isolated = present(true, true, 1, true);
  Check(isolated && isolated->depth && !isolated->motion && isolated->frame.sequence == sequence
        && isolated->depth_id == feed::internal::SurfaceId(depth.Get()), "single independent depth draw");
  context->CopyResource(staging.Get(), isolated->depth.Get());
  D3D11_MAPPED_SUBRESOURCE result{};
  Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &result)), "read single depth draw");
  const float near_one = *static_cast<const float*>(result.pData);
  context->Unmap(staging.Get(), 0);
  Check(near_one == .75f, "single depth draw uses the current near-one value");
  {
    // Reuse the Bridge VS observer with an actual depth draw. A later CPU
    // upload to the same buffer must not replace the matrix that drew it.
    namespace api = reshade::api;
    auto* reader = graph::window.tracker->depth_source.vertex.get();
    Check(reader != nullptr, "request the camera with independent depth and motion");
    constexpr float fx = float(HEIGHT) / WIDTH;
    std::array<float, 32> matrices{1, 0, 0, 2, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
                                   fx, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1.1f, -.9f, 0, 0, 1, 0};
    const api::resource cb{reinterpret_cast<uintptr_t>(bound.Get())};
    const api::resource_desc buffer{sizeof(matrices), api::memory_heap::gpu_only, api::resource_usage::constant_buffer};
    const api::subresource_data data{.data = matrices.data()};
    reader->buffers.Init(cb, buffer, &data);
    // The game does not bind this slot again after observation starts.
    single(dsv.Get());
    matrices[3] = 4;
    reader->buffers.Update(cb, 0, sizeof(matrices), matrices.data(), &reader->draws);
    bridge::Interval shared(context, color.Get());
    graph::DepthProjection pose_for_export;
    const auto reused = shared.Take(color.Get(), nullptr, EPOCH, ++sequence, true, true, true, false,
                                    {depth.Get(), &pose_for_export.camera, &pose_for_export.sample});
    Check(!reused && pose_for_export.camera.world_to_clip[3] == 2 * fx,
          "the same live DSV supplies its VS pose without a second depth copy");
    reader = graph::window.tracker->depth_source.vertex.get();
    Check(reader != nullptr, "the shared export still needs the camera on the next frame");
    matrices[3] = 2;
    reader->buffers.Update(cb, 0, sizeof(matrices), matrices.data(), &reader->draws);
    single(dsv.Get());
    matrices[3] = 4;
    reader->buffers.Update(cb, 0, sizeof(matrices), matrices.data(), &reader->draws);
    bridge::Interval frame(context, color.Get());
    const auto fields = frame.Take(color.Get(), nullptr, EPOCH, ++sequence, true, true);
    Check(fields && fields->depth && !frame.projection.reversed && frame.projection.camera.world_to_clip[3] == 2 * fx
              && !graph::window.tracker->depth_source.vertex,
          "forward-Z projection belongs to the drawn depth and observation stops on demand");
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto& vs = frame.trace.depth.camera;
    Check(vs.armed && vs.selected && vs.from_saved && (vs.bound_slots & 2) && (vs.readable_slots & 2)
              && vs.slot == 1 && vs.max_bytes >= sizeof(matrices), "depth copy keeps the contributing VS upload");
#endif
    namespace camera = renodx::addons::dlss5::bridge::camera_vs;
    camera::Observer observer;
    observer.Bind({.count = camera::kSlots, .type = api::descriptor_type::constant_buffer});
    Check(!observer.NeedBindings(), "an empty VS state only needs one binding snapshot");
    observer.Unknown();
    camera::Tally tally;
    camera::Looks11 looks;
    auto desc = constant_desc;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> mapped;
    Check(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &mapped)), "create mapped camera");
    const api::resource dynamic{reinterpret_cast<uintptr_t>(mapped.Get())};
    observer.Init(dynamic, buffer, nullptr);
    const auto write = [&](float translation) {
      observer.Invalidate(dynamic, &tally, true);
      matrices[3] = translation;
      D3D11_MAPPED_SUBRESOURCE bytes{};
      Check(SUCCEEDED(context->Map(mapped.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &bytes)), "upload camera");
      std::memcpy(bytes.pData, matrices.data(), sizeof(matrices));
      context->Unmap(mapped.Get(), 0);
    };
    write(3);
    context->VSSetConstantBuffers(1, 1, mapped.GetAddressOf());
    // The real VS binding predates the observer. There is no new Bind event.
    looks.Draw(context, observer, tally, WIDTH, HEIGHT);
    write(6);
    Check(!looks.Finish(observer, WIDTH, HEIGHT, false).values, "a learning copy cannot supply the pose");
    // Only the test synchronizes. A later successful read learns a location,
    // never a matrix for a different draw.
    context->CopyResource(staging.Get(), isolated->depth.Get());
    Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &result)), "retire the test draw");
    context->Unmap(staging.Get(), 0);
    const auto draw_camera = [&](float translation) {
      looks.Begin();
      tally = {};
      write(5);
      looks.Draw(context, observer, tally, WIDTH, HEIGHT);
      write(translation);
      looks.Draw(context, observer, tally, WIDTH, HEIGHT);
      looks.Draw(context, observer, tally, WIDTH, HEIGHT);
      write(12);
      looks.Draw(context, observer, tally, WIDTH, HEIGHT);
      return looks.Finish(observer, WIDTH, HEIGHT, false);
    };
    Check(!draw_camera(6).values, "pending layout cannot provide a new pose");
    const auto pose = draw_camera(9);
    Check(pose.values && pose.width == WIDTH && pose.height == HEIGHT, "learn VS binding from GPU");
    Check(SUCCEEDED(context->Map(pose.values.Get(), 0, D3D11_MAP_READ, 0, &result)), "read actual draw");
    matrices[3] = 9;
    Check(std::memcmp(result.pData, matrices.data(), sizeof(matrices)) == 0, "same-draw camera bytes");
    context->Unmap(pose.values.Get(), 0);
    renodx::addons::dlss5::bridge::SceneProjection seen;
    Check(pose.Read(context, seen) == S_OK && seen.world_to_clip[3] == 9.0 * fx,
          "mapped camera is current and survives the later discard");
    looks.Preserve(pose);
    const auto later = draw_camera(7);
    Check(later.values && later.values != pose.values && pose.Read(context, seen) == S_OK
              && seen.world_to_clip[3] == 9.0 * fx, "a later segment keeps the early temporal reader's pose intact");
    looks.Begin();
    Check(!looks.Finish(observer, WIDTH, HEIGHT, false).values, "no reuse across an empty depth interval");

    // Learn from a partial CPU upload. The next draw uses the same VS
    // range but the app switches to DISCARD for the entire buffer.
    ComPtr<ID3D11DeviceContext1> ranged;
    Check(SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged))), "VS range context");
    desc.ByteWidth = 512;
    ComPtr<ID3D11Buffer> large;
    Check(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &large)), "create ranged camera");
    const UINT start = 16, length = 16;
    ranged->VSSetConstantBuffers1(1, 1, large.GetAddressOf(), &start, &length);
    const api::resource ranged_cb{reinterpret_cast<uintptr_t>(large.Get())};
    constexpr UINT OFFSET = 16 * 16 + 64;
    observer.Unknown();
    observer.Init(ranged_cb, {512, api::memory_heap::gpu_only, api::resource_usage::constant_buffer}, nullptr);
    matrices[3] = 9;
    observer.Update(ranged_cb, OFFSET, sizeof(matrices), matrices.data());
    tally = {};
    looks.Draw(context, observer, tally, WIDTH, HEIGHT);
    Check(observer.Pick(tally).world_to_clip[3] == 9.0 * fx && observer.Learned().offset == 16,
          "the CPU matrix offset is relative to the VS binding");
    Check(!looks.Finish(observer, WIDTH, HEIGHT, true).values, "readable draws need no GPU pose");
    observer.Invalidate(ranged_cb, nullptr, true);
    matrices[3] = 13;
    D3D11_MAPPED_SUBRESOURCE write_range{};
    Check(SUCCEEDED(context->Map(large.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &write_range)), "map ranged camera");
    std::memset(write_range.pData, 0, desc.ByteWidth);
    std::memcpy(static_cast<uint8_t*>(write_range.pData) + OFFSET, matrices.data(), sizeof(matrices));
    context->Unmap(large.Get(), 0);
    tally = {};
    looks.Draw(context, observer, tally, WIDTH, HEIGHT);
    const auto moved = looks.Finish(observer, WIDTH, HEIGHT, false);
    Check(moved.values && SUCCEEDED(context->Map(moved.values.Get(), 0, D3D11_MAP_READ, 0, &result)), "read VS slice");
    context->Unmap(moved.values.Get(), 0);
    Check(moved.Read(context, seen) == S_OK && seen.world_to_clip[3] == 13.0 * fx,
          "GPU reads only the current pose at the learned byte offset");
    context->VSSetConstantBuffers(1, 1, bound.GetAddressOf());
  }
  upload();
  Check(!present(true, true), "a color-only interval has no previous depth");
  for (int i = 1; i < 8; ++i) Check(!present(true, true), "no depth during camera cut");
  Check(!graph::window.tracker && graph::window.resume_depth == context, "idle after losing displayed depth");
  for (int i = 0; i < 64; ++i) Check(!present(true, true), "no depth across a full retry");
  Check(!graph::window.tracker && graph::window.resume_depth == context, "remember the reader across periodic probes");
  graph::ResumeDepth(context);
  single(dsv.Get());
  Check(present(true, true, 1, true).has_value(), "recover on the first returning DSV draw during cooldown");
  single(dsv.Get());
  { bridge::Interval peer(context, other.Get()); }
  upload();
  Check(!present(true, true), "a peer Present closes an unassociated depth segment on the same context");
  single(dsv.Get(), target.Get());
  { bridge::Interval peer(context, other.Get()); }
  Check(present(true, true, 1).has_value(), "a peer does not own depth linked to this output");
  single(dsv.Get());
  const float clear_depth = 1.f;
  graph::Transfer(context, depth.Get(), nullptr, graph::graph::Kind::Clear, &clear_depth);
  context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, clear_depth, 0);
  Check(!present(true, true), "a cleared sparse segment has no live depth at Present");
  single(dsv.Get(), target.Get());
  Check(present(true, true, 1).has_value(), "one draw linked to the displayed output");
  ComPtr<ID3D11RenderTargetView> secondary;
  Check(SUCCEEDED(device->CreateRenderTargetView(other.Get(), nullptr, &secondary)), "secondary output view");
  upload();
  single(dsv.Get(), secondary.Get());
  Check(!present(true, true), "a draw into another output is not a standalone DSV");
  ComPtr<ID3D11Texture2D> another;
  ComPtr<ID3D11DepthStencilView> alternate;
  depth->GetDesc(&desc);
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &another))
        && SUCCEEDED(device->CreateDepthStencilView(another.Get(), nullptr, &alternate)), "secondary depth");
  upload();
  single(dsv.Get());
  single(alternate.Get());
  Check(!present(true, true), "a previous pick cannot disambiguate two independent depth draws");
  draw_view(Mode::NORMAL);
  const auto delivered = present(true, true);
  Check(delivered && delivered->depth && !delivered->motion && delivered->frame.sequence == sequence
        && delivered->depth_id == feed::internal::SurfaceId(depth.Get()), "Bridge completes D without a temporal pass");
  draw_view(Mode::REVERSED);
  const auto next = present(true, true);
  Check(next && next->depth && !next->motion && next->frame.sequence == sequence,
        "independent Bridge D keeps its own observation armed");
  const auto draws = graph::policy::kMinSceneDraws;
  draw_view(Mode::NORMAL);
  const auto linked = present(false, true, draws, false, another.Get());
  Check(linked && linked->depth && linked->depth_id == feed::internal::SurfaceId(depth.Get()),
        "a displayed DSV supersedes an unrelated export without needing M or SR");
  draw_view(Mode::NORMAL);
  Check(!present(false, true, draws, false, depth.Get()) && graph::window.tracker->depth_source.enabled,
        "a live export of that same DSV avoids a second depth copy and preserves tracking");
  draw_view(Mode::NORMAL);
  D3D11_TEXTURE2D_DESC raw_desc{};
  depth->GetDesc(&raw_desc);
  raw_desc.Format = DXGI_FORMAT_R32_TYPELESS;
  raw_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> saved;
  Check(SUCCEEDED(device->CreateTexture2D(&raw_desc, nullptr, &saved)), "pre-clear depth image");
  context->CopyResource(saved.Get(), depth.Get());
  graph::EndDepthSegment(context, dsv.Get(), &clear_depth, false, saved.Get());
  Check(graph::window.tracker->depth_source.image.copy == saved, "share one copy for this clear");
  context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, clear_depth, 0);
  const auto rescued = present(true, true);
  Check(rescued && rescued->depth && rescued->depth_id == feed::internal::SurfaceId(depth.Get()),
        "a saved segment survives retirement of another observer's candidate");
  // The application can clear the DSV and then draw the final picture
  // through a shader whose color inputs are not fully visible to the host.
  draw_view(Mode::PRECLEAR);
  graph::graph::Step late;
  late.Write(feed::internal::SurfaceId(color.Get()));
  late.clipped = true;
  graph::window.tracker->scene.trace.Record(late);
  const auto clipped = present(true, true);
  Check(clipped && clipped->depth && !clipped->motion && clipped->frame.sequence == sequence
        && clipped->depth_id == feed::internal::SurfaceId(depth.Get()),
        "unreadable post-processing does not veto the selected pre-clear depth");
  graph::window.tracker->scene.trace.Record(late);
  Check(!present(true, true) && graph::window.misses == 1,
        "an absent DSV cannot keep a previous pick alive as a current observation");
  draw_view(Mode::CONFLICT);
  graph::window.tracker->scene.trace.Record(late);
  Check(present(true, true).has_value(), "the next clear does not relabel an earlier depth segment");
  for (const auto mode : {Mode::REVERSED, Mode::NORMAL}) {
    draw_view(mode);
    // A small, depth-only draw uses the fullscreen observer. The D3D11
    // default LESS comparison writes .125 over .25 in both cases.
    const D3D11_VIEWPORT viewport{.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = .5f};
    context->RSSetViewports(1, &viewport);
    context->OMSetRenderTargets(0, nullptr, dsv.Get());
    context->OMSetDepthStencilState(nullptr, 0);
    context->PSSetShader(nullptr, nullptr, 0);
    graph::window.dirty.store(graph::Window::ALL);
    Check(!feed::internal::Observe(context, false), "keep the original depth-only draw");
    context->Draw(3, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->PSSetShader(pixel.Get(), nullptr, 0);
    context->CopyResource(staging.Get(), depth.Get());
    D3D11_MAPPED_SUBRESOURCE sample{};
    Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &sample)), "read depth-only draw");
    const float first = *static_cast<const float*>(sample.pData);
    context->Unmap(staging.Get(), 0);
    Check(first == .125f, "the small draw actually replaced the depth");
    graph::window.tracker->scene.trace.Record(late);
    const auto updated = present(true, true, graph::policy::kMinSceneDraws + 1);
    Check(bool(updated && updated->depth) == (mode == Mode::NORMAL),
          "track both matching and conflicting depth writes with no pixel shader");
  }
  draw_view(Mode::REVERSED);
  Check(!present(true, false) && graph::window.tracker && !graph::window.tracker->depth_source.enabled,
        "a legacy depth leaves only the Bridge motion request");
  draw_view(Mode::REVERSED);
  Check(!present(false, false) && !graph::window.tracker && scene::Snapshot().attempts == after.attempts,
        "closing Bridge discovery drops its interval without an SR evaluation");

  // Scriptable Unity stretches a low-resolution camera into the game
  // window. Its own pixel shader swaps the channels and writes alpha.
  {
    constexpr UINT W = WIDTH * 2, H = HEIGHT * 2;
    constexpr uint64_t SCALE = EPOCH + 3;
    context->ClearState();
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vertex.Get(), nullptr, 0);
    constexpr float FX = float(HEIGHT) / WIDTH;
    constexpr char BLIT[] = R"(
      Texture2D<float4> image : register(t3);
      float4 main(float4 p : SV_Position) : SV_Target {
        uint w, h;
        image.GetDimensions(w, h);
        float4 c = image.Load(int3(int2(p.xy * float2(w, h) / float2(640, 384)), 0));
        return float4(c.g, c.r, 1, c.a);
      }
    )";
    ComPtr<ID3DBlob> code;
    ComPtr<ID3D11PixelShader> stretch;
    Check(SUCCEEDED(D3DCompile(BLIT, sizeof(BLIT) - 1, nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &code, nullptr))
        && SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &stretch)), "Unity stretch");
    feed::internal::TagShader(stretch.Get(), code->GetBufferPointer(), code->GetBufferSize(), false);
    ComPtr<ID3D11Texture2D> low, screen, larger, readback;
    ComPtr<ID3D11ShaderResourceView> input;
    ComPtr<ID3D11RenderTargetView> camera_target, destination, temporary, screen_low_rt, scratch_rt;
    ComPtr<ID3D11Texture2D> screen_low, same_size_scratch;
    ComPtr<ID3D11ShaderResourceView> screen_low_read;
    constexpr char TRANSFER[] = R"(
      Texture2D<float4> image : register(t3);
      float4 main(float4 p : SV_Position) : SV_Target {
        float4 c = image.Load(int3(int2(p.xy), 0));
        return float4(c.g, c.r, c.b, 1);
      }
    )";
    ComPtr<ID3D11PixelShader> transfer;
    ComPtr<ID3DBlob> conversion;
    Check(SUCCEEDED(D3DCompile(TRANSFER, sizeof(TRANSFER) - 1, nullptr, nullptr, nullptr, "main", "ps_5_0",
                               0, 0, &conversion, nullptr))
      && SUCCEEDED(device->CreatePixelShader(conversion->GetBufferPointer(), conversion->GetBufferSize(), nullptr, &transfer)),
      "Unity camera to low screen shader");
    feed::internal::TagShader(transfer.Get(), conversion->GetBufferPointer(), conversion->GetBufferSize(), false);
    D3D11_TEXTURE2D_DESC shape{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET};
    Check(SUCCEEDED(device->CreateTexture2D(&shape, nullptr, &low))
          && SUCCEEDED(device->CreateRenderTargetView(low.Get(), nullptr, &camera_target))
          && SUCCEEDED(device->CreateShaderResourceView(low.Get(), nullptr, &input)), "scaled camera");
    auto intermediate = shape;
    intermediate.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    D3D11_RENDER_TARGET_VIEW_DESC low_rtv{.Format = shape.Format, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D};
    D3D11_SHADER_RESOURCE_VIEW_DESC low_srv{.Format = shape.Format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D};
    low_srv.Texture2D.MipLevels = 1;
    Check(SUCCEEDED(device->CreateTexture2D(&intermediate, nullptr, &screen_low))
          && SUCCEEDED(device->CreateTexture2D(&intermediate, nullptr, &same_size_scratch))
          && SUCCEEDED(device->CreateRenderTargetView(screen_low.Get(), &low_rtv, &screen_low_rt))
          && SUCCEEDED(device->CreateRenderTargetView(same_size_scratch.Get(), &low_rtv, &scratch_rt))
          && SUCCEEDED(device->CreateShaderResourceView(screen_low.Get(), &low_srv, &screen_low_read)), "Unity low screen and scratch");
    shape.Width = W;
    shape.Height = H;
    Check(SUCCEEDED(device->CreateTexture2D(&shape, nullptr, &screen))
          && SUCCEEDED(device->CreateTexture2D(&shape, nullptr, &larger))
          && SUCCEEDED(device->CreateRenderTargetView(screen.Get(), nullptr, &destination))
          && SUCCEEDED(device->CreateRenderTargetView(larger.Get(), nullptr, &temporary)), "native targets");
    shape.BindFlags = 0;
    shape.Usage = D3D11_USAGE_STAGING;
    shape.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Check(SUCCEEDED(device->CreateTexture2D(&shape, nullptr, &readback)), "stretch readback");
    ComPtr<ID3D11Buffer> camera_buffer;
    const D3D11_BUFFER_DESC cb_desc{.ByteWidth = 128, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    Check(SUCCEEDED(device->CreateBuffer(&cb_desc, nullptr, &camera_buffer)), "scale camera CB");
    static bool native_picture = false;
    static unsigned evaluations = 0;
    const auto dispatch = [](const sr::FrameDx11& frame) noexcept {
      ++evaluations;
      Check(frame.color.resource && frame.depth.resource && frame.motion.resource
            && frame.render_width == WIDTH && frame.render_height == HEIGHT
            && frame.output_width == (native_picture ? WIDTH : W) && frame.output_height == (native_picture ? HEIGHT : H)
            && !frame.discovered_motion
            && frame.depth_inverted && frame.jitter_x == 0.f && frame.jitter_y == 0.f, "scale uses scene guides");
      ComPtr<ID3D11UnorderedAccessView> view;
      Check(SUCCEEDED(device->CreateUnorderedAccessView(frame.output.resource, nullptr, &view)), "private upscale result");
      const float red[]{1.f, 0.f, 0.f, 1.f};
      frame.immediate->ClearUnorderedAccessViewFloat(view.Get(), red);
      return next_result;
    };
    const auto restore = target;
    target = camera_target;
    uint64_t number = 0;
    for (unsigned step = 0; step < 26; ++step) {
      const bool separate = step >= 20;
      const bool camera = step >= 9;
      const bool overwritten = step == 14;
      const bool interface_draw = step == 10 || step == 14 || step == 16;
      native_picture = step >= 15 && !separate;
      const auto epoch = SCALE + camera + native_picture + (separate ? 3 : 0);
      const auto w = native_picture ? WIDTH : W, h = native_picture ? HEIGHT : H;
      auto* shown = native_picture ? low.Get() : screen.Get();
      const bool indirect = (!camera && step >= 4) || step == 13;
      const bool lost = step == 7;
      const bool blocked = step == 3 || step == 12 || step == 18;
      const bool written = step == 1 || step == 6 || lost || step == 10 || step == 13 || step == 16 || step == 19
                        || (separate && step >= 22 && step != 25);
      scene::OnPresent(context, number, epoch, true, true, dispatch, Retire, {}, 0, blocked);
      const feed::UnityRequest request = camera
          ? feed::UnityRequest{.owner = 773, .motion = true, .layer = true, .scene_sr = true}
          : feed::UnityRequest{773, true, false, WIDTH, HEIGHT, true};
      feed::OnPresent(context, number, w, h, true, epoch, shown, true, feed::MotionFamily::eNone, true, 1, nullptr, request);
      ++number;
      namespace api = reshade::api;
      auto& buffers = graph::window.tracker->depth_source.vertex->buffers;
      std::array<float, 32> pose{1, 0, 0, float(number), 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
                                  FX, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1.1f, -.9f, 0, 0, 1, 0};
      const api::resource cb{reinterpret_cast<uintptr_t>(camera_buffer.Get())};
      if (!buffers.Known(cb)) buffers.Init(cb, {128, api::memory_heap::gpu_only, api::resource_usage::constant_buffer}, nullptr);
      context->UpdateSubresource(camera_buffer.Get(), 0, nullptr, pose.data(), 0, 0);
      buffers.Update(cb, 0, sizeof(pose), pose.data());
      context->VSSetConstantBuffers(1, 1, camera_buffer.GetAddressOf());
      context->PSSetShader(pixel.Get(), nullptr, 0);
      draw_view(Mode::NORMAL);
      const bool failure = step == 2 || step == 11 || step == 17;
      next_result = failure ? sr::DispatchResult::FAILED : sr::DispatchResult::SUCCESS;
      if (camera) {
        // A recognized but not yet qualified generic temporal pass can run
        // earlier in the same Unity camera interval. Its learning history
        // is not a write receipt and must not consume AfterEverything.
        feed::Pass observed{.frame = graph::window.tracker->frame, .index = 1};
        observed.graph.accepted = true;
        Check(!scene::OnPass(context, observed, {}), "earlier observed TAA has no delivery");
        const auto prior = evaluations;
        feed::UnityScene(773, number - 1);
        feed::UnityScene(773, number - 1);
        if (!separate) Check(evaluations == prior + (written || failure || overwritten),
                             "evaluate once at AfterEverything, before the next game draw");
        if (separate) {
          const auto evaluated = evaluations;
          D3D11_VIEWPORT camera_area{.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1};
          context->RSSetViewports(1, &camera_area);
          const auto blit = [&](ID3D11RenderTargetView* out, ID3D11ShaderResourceView* source) {
            context->OMSetRenderTargets(1, &out, nullptr);
            context->PSSetShader(transfer.Get(), nullptr, 0);
            context->PSSetShaderResources(3, 1, &source);
            graph::window.dirty.store(graph::Window::ALL);
            Check(!feed::internal::Observe(context, false, {}, {.count = 3}), "preserve the actual low-resolution game transfer");
            context->Draw(3, 0);
            ComPtr<ID3D11ShaderResourceView> restored;
            context->PSGetShaderResources(3, 1, &restored);
            Check(restored.Get() == source, "restore camera SRV after private screen transfer");
          };
          blit(scratch_rt.Get(), input.Get());
          ComPtr<ID3D11BlendState> rgb;
          if (step == 23) {
            const float clear[]{0, 0, 0, .25f};
            context->ClearRenderTargetView(screen_low_rt.Get(), clear);
            D3D11_BLEND_DESC blend = CD3D11_BLEND_DESC(D3D11_DEFAULT);
            blend.RenderTarget[0].RenderTargetWriteMask = 7;
            Check(SUCCEEDED(device->CreateBlendState(&blend, &rgb)), "Unity RGB-only transfer");
            context->OMSetBlendState(rgb.Get(), nullptr, UINT_MAX);
          }
          blit(screen_low_rt.Get(), input.Get());
          context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
          if (step == 24) graph::Transfer(context, low.Get(), nullptr, graph::graph::Kind::Clear);
          const D3D11_VIEWPORT ui_area{11.f, 20.f, 30.f, 10.f, 0.f, 1.f};
          context->RSSetViewports(1, &ui_area);
          context->PSSetShader(pixel.Get(), nullptr, 0);
          graph::window.dirty.store(graph::Window::ALL);
          graph::GeometryDraw(context, false, {.count = 3}, 1);
          context->Draw(3, 0);
          if (step == 25) {
            const float green[]{0, .75f, 0, 1};
            graph::Transfer(context, screen_low.Get(), nullptr, graph::graph::Kind::Clear);
            context->ClearRenderTargetView(screen_low_rt.Get(), green);
          }
          context->OMSetRenderTargets(0, nullptr, nullptr);
          Check(evaluations == evaluated && evaluated <= prior + 1, "screen UI never re-evaluates SR");
        }
        if (interface_draw) {
          D3D11_RASTERIZER_DESC raster = CD3D11_RASTERIZER_DESC(D3D11_DEFAULT);
          raster.ScissorEnable = TRUE;
          ComPtr<ID3D11RasterizerState> ui_raster;
          Check(SUCCEEDED(device->CreateRasterizerState(&raster, &ui_raster)), "Unity clipped camera");
          const D3D11_VIEWPORT camera_viewport = native_picture
              ? D3D11_VIEWPORT{0.f, 0.f, float(WIDTH), float(HEIGHT), 0.f, 1.f}
              : D3D11_VIEWPORT{11.f, 9.f, 80.f, 50.f, 0.f, 1.f};
          context->RSSetState(ui_raster.Get());
          context->RSSetViewports(1, &camera_viewport);
          context->OMSetRenderTargets(1, camera_target.GetAddressOf(), dsv.Get());
          graph::window.dirty.store(graph::Window::ALL);
          for (bool visible : {false, true}) {
            const D3D11_RECT rect{10, visible ? 20 : 10, 40, visible ? 30 : 18};
            const float cleared = visible ? 1.f : 0.f;
            context->RSSetScissorRects(1, &rect);
            graph::UnityDepthClear(context, dsv.Get(), &cleared, nullptr);
            graph::EndDepthSegment(context, dsv.Get(), &cleared, false);
            context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, cleared, 0);
            if (!visible) {
              Check(!feed::internal::Observe(context, false, {}, {.count = 3}), "keep the low-resolution game draw");
            } else {
              graph::GeometryDraw(context, false, {.count = 3}, 2);
            }
            UINT n = 1, m = 1;
            D3D11_RECT back{};
            D3D11_VIEWPORT original{};
            context->RSGetScissorRects(&m, &back);
            context->RSGetViewports(&n, &original);
            ComPtr<ID3D11RenderTargetView> main;
            ComPtr<ID3D11DepthStencilView> z;
            context->OMGetRenderTargets(1, &main, &z);
            Check(main == camera_target && z == dsv && n == 1 && m == 1 && !std::memcmp(&rect, &back, sizeof(rect))
                  && !std::memcmp(&camera_viewport, &original, sizeof(camera_viewport)), "restore Unity camera, DSV, viewport and scissor");
            context->DrawInstanced(3, visible ? 2 : 1, 0, 0);
          }
          context->OMSetRenderTargets(0, nullptr, nullptr);
          context->RSSetState(nullptr);
          Check(evaluations == prior + 1, "UI must not evaluate the camera a second time");
        }
        if (overwritten) {
          graph::Transfer(context, low.Get(), nullptr, graph::graph::Kind::Clear);
          const float green[]{0, .75f, 0, 1};
          context->ClearRenderTargetView(camera_target.Get(), green);
        }
        if (native_picture) {
          const auto proof = feed::FinishGraph(context, number, epoch, w, h, shown);
          bool committed = false;
          if (scene::QualifyDisplay(context, number, epoch, {}, proof) == scene::DisplayStatus::READY)
            scene::Read(context, number, epoch, &committed);
          Check(!proof.confirmed && !proof.scale_pass && committed == written, "camera event is not a TAA or scale draw");
          context->CopySubresourceRegion(readback.Get(), 0, 0, 0, 0, shown, 0, nullptr);
          D3D11_MAPPED_SUBRESOURCE camera_readback{};
          Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &camera_readback)), "read Unity camera");
          const auto rgba = *static_cast<const uint32_t*>(camera_readback.pData);
          if (interface_draw)
            Check(static_cast<const uint32_t*>(camera_readback.pData)[20 * camera_readback.RowPitch / 4 + 11] == 0xff004080u,
                  "in-place DLAA retains later native-size interface draws");
          context->Unmap(readback.Get(), 0);
          Check(rgba == (written ? 0xff0000ffu : 0xff004080u), "only successful DLAA can update the camera");
          Check(proof.before_ui && proof.before_ui.Get() != shown, "camera layer has its own lifetime");
          context->CopySubresourceRegion(readback.Get(), 0, 0, 0, 0, proof.before_ui.Get(), 0, nullptr);
          Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &camera_readback)), "read updated camera layer");
          const auto layer = *static_cast<const uint32_t*>(camera_readback.pData);
          if (interface_draw)
            Check(static_cast<const uint32_t*>(camera_readback.pData)[20 * camera_readback.RowPitch / 4 + 11] == rgba,
                  "in-place clean layer precedes native-size interface draws");
          context->Unmap(readback.Get(), 0);
          Check(layer == rgba, "HUD-less color must follow the successful writer");
          continue;
        }
      }
      context->PSSetShader(stretch.Get(), nullptr, 0);
      auto& game_read = separate ? screen_low_read : input;
      context->PSSetShaderResources(3, 1, game_read.GetAddressOf());
      const D3D11_VIEWPORT area{.Width = float(W), .Height = float(H), .MaxDepth = 1};
      context->RSSetViewports(1, &area);
      context->OMSetRenderTargets(1, indirect ? temporary.GetAddressOf() : destination.GetAddressOf(), nullptr);
      graph::window.dirty.store(graph::Window::ALL);
      const auto took = feed::internal::Observe(context, false, {}, {.count = 3});
      if (took != written && separate) {
        const auto& view = *graph::window.tracker->unity;
        std::fprintf(stderr, "Unity step=%u took=%d expected=%d learned=%llu/%u,%u role=%llu slots=%u private=%llu draws=%u\n",
            step, int(took), int(written), static_cast<unsigned long long>(view.screen_role.serial), view.screen_role.sameTexture,
            view.screen_role.sameBind, static_cast<unsigned long long>(feed::internal::SurfaceId(screen_low.Get())), view.sized_count,
            static_cast<unsigned long long>(view.screen_output), evaluations);
      }
      Check(took == written, "only an evaluated, routed camera replaces the stretch input");
      if (!took) context->Draw(3, 0);
      ComPtr<ID3D11ShaderResourceView> restored;
      context->PSGetShaderResources(3, 1, &restored);
      Check(restored == game_read, "the game sees its original SRV after the scale draw");
      context->OMSetRenderTargets(0, nullptr, nullptr);
      ID3D11ShaderResourceView* empty = nullptr;
      context->PSSetShaderResources(3, 1, &empty);
      if (indirect && !lost) {
        graph::Transfer(context, screen.Get(), larger.Get(), graph::graph::Kind::Copy);
        context->CopyResource(screen.Get(), larger.Get());
      }
      const auto proof = feed::FinishGraph(context, number, epoch, W, H, screen.Get());
      bool committed = false;
      const auto state = scene::QualifyDisplay(context, number, epoch, {}, proof);
      auto recovered = state == scene::DisplayStatus::READY ? scene::Read(context, number, epoch, &committed) : std::nullopt;
      bool reconstructed = false;
      scene::CompleteDepth(context, proof, recovered, nullptr, false, false, &reconstructed);
      Check(committed == (written && !lost) && !proof.confirmed, "a missing final blit cannot claim SR or TAA");
      context->CopyResource(readback.Get(), indirect ? larger.Get() : screen.Get());
      D3D11_MAPPED_SUBRESOURCE result{};
      Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &result)), "read processed stretch");
      const auto rgba = *static_cast<const uint32_t*>(result.pData);
      if (interface_draw && !overwritten) {
        const auto at = [&](UINT x, UINT y) { return static_cast<const uint32_t*>(result.pData)[y * result.RowPitch / 4 + x]; };
        Check(at(22, 20) == rgba && at(21, 40) == rgba && at(22, 39) == rgba && at(80, 40) == rgba
              && at(22, 40) == 0xffff8040u && at(79, 59) == 0xffff8040u && at(79, 60) == rgba,
              "Unity projected UI honors scaled viewport, clip and depth clears before and after rebinding");
      }
      if (separate && written) {
        Check(static_cast<const uint32_t*>(result.pData)[45 * result.RowPitch / 4 + 26] == 0xffff8040u,
              "the separate screen keeps UI at the scaled viewport");
      }
      context->Unmap(readback.Get(), 0);
      Check(rgba == (separate ? (written ? (step == 23 ? 0x40ff00ffu : 0xffff00ffu) : step == 25 ? 0xffff00bfu : 0xffff4080u)
                              : written ? 0xffffff00u : overwritten ? 0xffff00bfu : 0xffff8040u),
            "the original game shader keeps its color transform and later writes");
      if (camera && committed) {
        Check(proof.before_ui && proof.before_ui != screen, "post-blit layer was not saved");
        context->CopyResource(readback.Get(), proof.before_ui.Get());
        Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &result)), "read post-blit scene layer");
        const auto layer = *static_cast<const uint32_t*>(result.pData);
        if (interface_draw || separate)
          Check(static_cast<const uint32_t*>(result.pData)[40 * result.RowPitch / 4 + 22] == rgba,
                "Unity clean layer uses the game transfer without the earlier UI");
        context->Unmap(readback.Get(), 0);
        Check(layer == rgba, "the SR layer includes the game's display transform");
      }
    }
    std::puts("PASS Unity AfterEverything, UI rebind and scaled raster, depth clears, HUD-less, overwrite and SDK recovery");
    scene::Reset();
    feed::Reset(context);
    ID3D11Buffer* unbound = nullptr;
    context->VSSetConstantBuffers(1, 1, &unbound);
    context->PSSetShader(pixel.Get(), nullptr, 0);
    target = restore;
  }

  feed::SetObserver(nullptr);
  feed::Reset();
  scene::Reset();
  context->ClearState();
  std::puts("PASS DX11 displayed depth without motion or temporal pass");
}

void CheckBridgeSource(ID3D11DeviceContext* context) {
  namespace bridge = renodx::addons::dlss5::bridge::scene11;
  namespace feed = scene::feed;
  scene::ue4::test::Fixture source;
  constexpr UINT W = 32, H = 24;
  context->ClearState();
  Check(source.SetupTaau(context, W, H, W * 2, H * 2), "bridge TAAU setup");
  auto& data = source.resources;
  std::array<std::array<uint16_t, 4>, W * H> encoded{};
  encoded[1] = {49119, 40943, 0, 0};
  context->UpdateSubresource(data.inputs[3].Get(), 0, nullptr, encoded.data(), W * sizeof(encoded[0]), 0);
  feed::SetObserver(scene::OnPass, scene::SHADER_CRC32, scene::TAAU_SHADER_CRC32, true);
  const auto attempts = scene::Snapshot().attempts;
  uint64_t route = 27, sequence = 0;
  const auto present = [&](bool request = true) {
    bridge::Interval frame(context, &source);
    return frame.Take(data.outputs[0].Get(), nullptr, route, ++sequence, request, request);
  };
  const auto dispatch = [&] {
    Check(source.Advance(), "bridge TAAU history swap");
    auto& mirror = feed::internal::constants;
    mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), reinterpret_cast<uintptr_t>(source.globals.Get()),
                 sizeof(data.globals), 0, UINT64_MAX, data.globals.data());
    mirror.Write(reinterpret_cast<uintptr_t>(device.Get()), reinterpret_cast<uintptr_t>(source.view.Get()),
                 sizeof(data.view), 0, UINT64_MAX, data.view.data());
    Check(!feed::internal::Observe(context, true, source.pass.groups), "bridge never replaces the game dispatch");
  };

  const auto pixel_pair = [&](ID3D11Texture2D* texture, DXGI_FORMAT format, auto verify) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    Check(desc.Width == W && desc.Height == H && desc.Format == format, "private scene field extent and type");
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "bridge field staging");
    context->CopyResource(staging.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE map{};
    Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)), "bridge GPU readback");
    const bool valid = verify(map.pData);
    context->Unmap(staging.Get(), 0);
    Check(valid, "camera hole and packed velocity use their own sources");
  };

  Check(!present(), "bridge arms on demand");
  dispatch();
  Check(!present(), "learn the actual bound constant ranges first");
  dispatch();
  const auto first = present();
  Check(first && first->depth && first->jitter_known && first->motion && first->discovered_motion
            && first->coverage && !first->camera_known, "keep the object's own M before camera history is available");
  pixel_pair(first->coverage.Get(), DXGI_FORMAT_R8_UINT, [](const void* raw) {
    const auto* src = static_cast<const uint8_t*>(raw);
    return src[0] == 0 && src[1] == 2;
  });
  dispatch();
  const auto next = present();
  Check(next && next->frame.epoch == route && next->frame.sequence == sequence && next->width == W && next->height == H
        && next->frame.width == W * 2 && next->frame.height == H * 2 && next->motion && next->depth && next->coverage
        && !next->discovered_motion && next->jitter_known && next->previous_jitter_known && next->camera_known
        && next->previous_jitter_x == first->jitter_x && next->jitter_x == -.25f && next->jitter_y == -.5f
        && !next->color && scene::Snapshot().attempts == attempts, "source temporal fields without a depth observer or SR");
  pixel_pair(next->coverage.Get(), DXGI_FORMAT_R8_UINT, [](const void* raw) {
    const auto* src = static_cast<const uint8_t*>(raw);
    return src[0] == 1 && src[1] == 2;
  });
  pixel_pair(next->depth.Get(), DXGI_FORMAT_R32_FLOAT, [](const void* raw) {
    const auto* z = static_cast<const float*>(raw);
    return z[0] == .25f && z[1] == .25f;
  });
  pixel_pair(next->motion.Get(), DXGI_FORMAT_R16G16_FLOAT, [](const void* raw) {
    const auto* uv = static_cast<const uint16_t*>(raw);
    // Exact binary16 camera delta (+1/32, +1/16), opposite X sign for game velocity.
    return uv[0] == 0x2800 && uv[1] == 0x2c00 && (uv[2] & 0x8000) && uv[3] > 0 && uv[3] < 0x8000;
  });
  dispatch();
  ++route;
  Check(!present(), "a new route cannot inherit the previous dispatch");
  dispatch();
  { bridge::Interval skipped(context, &source); }
  Check(!feed::internal::active_context.load() && !present(), "skipped source Present breaks the interval");
  Check(!present(false) && !feed::internal::active_context.load(), "no demand retires the observer");
  feed::SetObserver(nullptr);
  context->ClearState();
}

void CheckCurrentMotion(ID3D11DeviceContext* context) {
  scene::Reset();
  scene::ue4::test::Fixture source;
  Check(source.Setup(context), "motion-only setup");
  source.UseCpuView();
  const auto& pass = source.pass;
  auto& buffers = source.resources;
  bool continuous = false;
  const auto read = [&] {
    scene::OnPresent(context, pass.frame.sequence - 1, pass.frame.epoch, true, false, nullptr, nullptr);
    Check(!scene::OnPass(context, pass, buffers), "motion-only observation leaves TAA intact");
    return scene::Read(context, pass.frame.sequence, pass.frame.epoch, nullptr, &continuous);
  };
  const auto first = read();
  Check(first && first->depth && !continuous && (!first->motion || (first->discovered_motion && first->coverage)),
        "a first frame can only contain the game's masked motion, not camera history");
  const auto globals = buffers.globals;
  Check(source.Advance(), "repeat phase with a real history exchange");
  for (const auto reg : {30, 126}) {
    std::memcpy(buffers.view.data() + reg * 16, buffers.view.data() + 126 * 16 + 8, 8);
  }
  std::memcpy(buffers.globals.data() + 28 * 16, globals.data() + 28 * 16, 8);
  source.Bind();
  const auto repeated = read();
  Check(continuous && repeated && repeated->depth && repeated->motion && repeated->previous_jitter_known
        && repeated->jitter_x == repeated->previous_jitter_x && repeated->jitter_y == repeated->previous_jitter_y,
        "two matching raster phases do not invalidate motion");
  source.UseGpuView();
  Check(source.Advance(), "GPU motion evidence");
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto checks = scene::Snapshot().ue4_phase.checks;
#endif
  // No Map, Flush or test-only completion point between decode and Read.
  const auto immediate = read();
  const auto again = scene::Read(context, pass.frame.sequence, pass.frame.epoch);
  Check(continuous && immediate && immediate->motion && immediate->depth && immediate->coverage
        && !immediate->camera_known && !immediate->previous_jitter_known
        && again && again->motion == immediate->motion && again->coverage == immediate->coverage,
        "two readers share this dispatch while the asynchronous camera check can still be pending");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(scene::Snapshot().ue4_phase.checks == checks + 1, "only one phase poll per output");
#endif
  scene::Reset();
}

scene::feed::discovery::DisplayProof DisplayOf(const scene::feed::Pass& pass) {
  return {.frame = pass.frame, .pass_index = pass.index, .shader_generation = pass.shader.generation, .layout = pass.graph.layout,
          .color_id = pass.inputs[pass.graph.color].id, .history_id = pass.inputs[pass.graph.history].id,
          .output_id = pass.outputs[0].id, .confirmed = true};
}

void MovingBands(UINT n, std::vector<uint32_t>& color, std::vector<std::array<float, 2>>& motion) {
  using namespace scene::feed::camera_test;
  for (UINT y = 0; y < HEIGHT; ++y) {
    const int dx = y < HEIGHT / 2 ? 4 : -6;
    const int dy = y < HEIGHT / 2 ? 2 : 4;
    for (UINT x = 0; x < WIDTH; ++x) {
      UINT key = ((x + n * dx) >> 1) * 0x219C8975u ^ ((y + n * dy) >> 1) * 0xF32119DBu;
      key ^= key >> 13;
      color[y * WIDTH + x] = (key * 0x85EBCA6Bu) >> 31 ? 0x781e03c0u : 0u;
      motion[y * WIDTH + x] = {float(dx) / WIDTH, float(dy) / HEIGHT};
    }
  }
}

// An opaque post pass can leave no recognizable TAA. Follow the whole
// source interval, including a frame-ending clear of both candidate RTs.
void CheckBridgeVelocity(ID3D11DeviceContext* context) {
  namespace bridge = renodx::addons::dlss5::bridge::scene11;
  namespace feed = scene::feed;
  namespace graph = feed::discovery;
  using namespace feed::camera_test;
  context->ClearState();
  feed::SetObserver(scene::OnPass);
  D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                            .Format = DXGI_FORMAT_R11G11B10_FLOAT, .SampleDesc = {1, 0},
                            .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
  ComPtr<ID3D11Texture2D> color, planes[2];
  ComPtr<ID3D11RenderTargetView> views[2];
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &color)), "displayed luma");
  desc.Format = DXGI_FORMAT_R32G32_FLOAT;
  for (UINT i = 0; i < 2; ++i) {
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &planes[i]))
          && SUCCEEDED(device->CreateRenderTargetView(planes[i].Get(), nullptr, &views[i])), "two velocity targets");
  }
  const auto sample = [&]<class T>(ID3D11Texture2D* image, T& value) {
    D3D11_TEXTURE2D_DESC cpu{};
    image->GetDesc(&cpu);
    cpu.Width = cpu.Height = 1;
    cpu.Usage = D3D11_USAGE_STAGING;
    cpu.BindFlags = 0;
    cpu.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    Check(SUCCEEDED(device->CreateTexture2D(&cpu, nullptr, &staging)), "velocity sample");
    const D3D11_BOX box{128, 32, 0, 129, 33, 1};
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, image, 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "finish velocity sample");
    std::memcpy(&value, mapped.pData, sizeof(value));
    context->Unmap(staging.Get(), 0);
  };
  std::vector<uint32_t> pixels(WIDTH * HEIGHT);
  std::vector<std::array<float, 2>> motion(WIDTH * HEIGHT);
  const D3D11_VIEWPORT viewport{.Width = float(WIDTH), .Height = float(HEIGHT), .MaxDepth = 1};
  context->RSSetViewports(1, &viewport);
  uint64_t sequence = 0;
  const auto present = [&](bool vectors) {
    bridge::Interval frame(context, color.Get());
    return frame.Take(color.Get(), nullptr, 937, ++sequence, vectors, false);
  };
  Check(!present(true), "open a Bridge source with no depth or SR request");
  constexpr UINT LAST = graph::policy::kMinAuditPairs + 3;
  for (UINT n = 0; n <= LAST; ++n) {
    MovingBands(n, pixels, motion);
    context->UpdateSubresource(color.Get(), 0, nullptr, pixels.data(), WIDTH * 4, 0);
    for (UINT i = 0; i < 2; ++i) {
      // Higher draw count wins the first pick. Only the other field
      // actually matches the displayed colors.
      if (i) context->UpdateSubresource(planes[i].Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
      else {
        constexpr float wrong[4]{30.f, 30.f};
        context->ClearRenderTargetView(views[i].Get(), wrong);
      }
      context->OMSetRenderTargets(1, views[i].GetAddressOf(), nullptr);
      graph::window.dirty.store(graph::Window::ALL);
      for (UINT draw = 0; draw < 2 - i; ++draw) graph::GeometryDraw(context);
      context->OMSetRenderTargets(0, nullptr, nullptr);
      graph::Transfer(context, planes[i].Get(), nullptr, graph::graph::Kind::Clear);
      constexpr float black[4]{};
      context->ClearRenderTargetView(views[i].Get(), black);
    }
    ComPtr<ID3D11Predicate> predicate;
    if (n == LAST) {
      const D3D11_QUERY_DESC query{D3D11_QUERY_OCCLUSION_PREDICATE};
      Check(SUCCEEDED(device->CreatePredicate(&query, &predicate)), "a predicate left set at Present");
      context->Begin(predicate.Get());
      context->End(predicate.Get());
      context->SetPredication(predicate.Get(), TRUE);
    }
    auto fields = present(true);
    if (predicate) {
      ComPtr<ID3D11Predicate> current;
      BOOL expected = FALSE;
      context->GetPredication(&current, &expected);
      Check(current == predicate && expected, "leave the game's predicate intact");
      context->SetPredication(nullptr, FALSE);
    }
    uint32_t finished;
    sample(color.Get(), finished);
    if (n < LAST) {
      Check(!fields || !fields->motion, "the disproven target was never published");
      continue;
    }
    Check(fields && fields->frame.sequence == sequence && fields->motion && fields->coverage
          && fields->discovered_motion && !fields->depth, "the Bridge publishes a proven M on its own");
    std::array<uint16_t, 2> uv;
    uint8_t valid;
    sample(fields->motion.Get(), uv);
    sample(fields->coverage.Get(), valid);
    using DirectX::PackedVector::XMConvertHalfToFloat;
    Check(valid == 2 && std::abs(XMConvertHalfToFloat(uv[0]) * WIDTH - 4.f) < .04f
          && std::abs(XMConvertHalfToFloat(uv[1]) * HEIGHT - 2.f) < .04f, "selected game UV and coverage");
  }
  Check(!present(false), "retire the Bridge scene observation");
  // A separate scene pass can already supply this frame's phase when the
  // display reader is completing a missing motion plane after a reset.
  const feed::Frame frame{.sequence = ++sequence, .epoch = 938, .width = WIDTH, .height = HEIGHT};
  bool reuse = false;
  Check(graph::Advance(context, frame, color.Get(), true, false, &reuse, false, 0, {}, true),
        "new display motion interval");
  const float stationary[4]{};
  context->ClearRenderTargetView(views[1].Get(), stationary);
  context->OMSetRenderTargets(1, views[1].GetAddressOf(), nullptr);
  graph::GeometryDraw(context);
  context->OMSetRenderTargets(0, nullptr, nullptr);
  const feed::Surface field{.id = feed::internal::SurfaceId(planes[1].Get()), .width = WIDTH, .height = HEIGHT,
                            .format = DXGI_FORMAT_R32G32_FLOAT, .storage = DXGI_FORMAT_R32G32_FLOAT,
                            .kind = feed::Kind::MOTION, .motion_encoding = {discovery_gate::MotionEncoding::Basis::NDC_CURRENT}};
  graph::DisplayProof proof;
  {
    std::lock_guard lock(graph::window.mutex);
    graph::window.tracker->velocity.Bind(field, planes[1], field.id);
    proof = graph::window.Finish(color.Get());
  }
  Check(proof.motion == field.id, "display motion was selected");
  std::optional<scene::ue4::Fields> current{std::in_place};
  current->frame = frame;
  current->width = WIDTH;
  current->height = HEIGHT;
  current->jitter_known = true;
  current->jitter_x = .25f;
  current->jitter_y = -.125f;
  current->game_reset = true;
  Check(scene::CompleteLive(context, color.Get(), proof, current, true, false)
            && current->motion && current->coverage && !current->previous_jitter_known && current->game_reset,
        "current-only motion can use an observed phase on a reset frame");
  std::array<uint16_t, 2> corrected;
  uint8_t coverage;
  sample(current->motion.Get(), corrected);
  sample(current->coverage.Get(), coverage);
  using DirectX::PackedVector::XMConvertHalfToFloat;
  Check(coverage == 2 && std::abs(XMConvertHalfToFloat(corrected[0]) * WIDTH - current->jitter_x) < .001f
            && std::abs(XMConvertHalfToFloat(corrected[1]) * HEIGHT - current->jitter_y) < .001f,
        "remove only the current displacement from a dense NDC field");
  graph::Reset();
  feed::SetObserver(nullptr);
  context->ClearState();
}

// Exercise the real owner and its single-consumption GPU ticket. The shader
// has no game-specific identity. Independent motion in two bands disambiguates
// a row reflection from a sign change. All samples initially have game MV.
void CheckAuditedMotion(ID3D11DeviceContext* context, bool with_depth) {
  namespace feed = renodx::addons::dlss5::scene_feed::dx11;
  using namespace feed::camera_test;
  scene::Reset();
  Check(fixture.Setup(context, WIDTH, HEIGHT), "generic temporal fixture");
  auto& pass = fixture.pass;
  auto& resources = fixture.resources;
  pass.shader.crc32 = 0xABCDEF;
  pass.shader.generation = 1901;
  pass.shader.globals_registers = 1;
  pass.shader.view_registers = 4;
  pass.graph = {.temporal = true, .accepted = true, .layout = 3, .color = 1, .depth = 2, .motion = 3,
                .history = 5, .output = 0, .width = WIDTH, .height = HEIGHT, .depth_draws = 2,
                .motion_draws = 1, .reversed = true};
  if (!with_depth) {
    pass.graph.depth = UINT32_MAX;
    pass.graph.depth_draws = 0;
    pass.graph.reversed.reset();
    fixture.srvs[2].Reset();
    fixture.srvs[4].Reset();
  }
  fixture.UseCpuView();
  resources.globals_valid_bytes = 16;
  resources.view_valid_bytes = 64;
  auto& texture = resources.inputs[3];
  auto& view = fixture.srvs[3];
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  for (const auto format : {DXGI_FORMAT_R16G16B16A16_SNORM, DXGI_FORMAT_R32G32_FLOAT}) {
    desc.Format = format;
    ComPtr<ID3D11Texture2D> actual;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, texture.ReleaseAndGetAddressOf()))
              && SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, view.ReleaseAndGetAddressOf()))
              && feed::internal::ReadSurface(view.Get(), pass.frame, 3, 0, format, &pass.inputs[3], &actual)
              && pass.inputs[3].kind == feed::Kind::MOTION && pass.inputs[3].format == format,
          "typed generic velocity binding");
  }
  desc.Width = desc.Height = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = desc.MiscFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> sync;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &sync)), "test-only completion sample");
  std::vector<uint32_t> color(WIDTH * HEIGHT);
  std::vector<std::array<float, 2>> motion(WIDTH * HEIGHT);
  const auto before = scene::Snapshot();
  bool takeover = false;
  bool saw_motion = false, saw_depth = false, without_camera = false;
  bool force_no_camera = false, unknown_pair_tested = false;
  ComPtr<ID3D11Texture2D> attachment;
  const auto draw = [&](UINT n, bool hole, bool needs_motion, bool immediate = false, bool empty = false) {
    if (n) Check(fixture.Advance(), "generic history exchange");
    WriteProjection(resources, n);
    // A generic producer need not expose a CPU mirror of either CB.
    const bool no_camera = force_no_camera || n <= ::scene_feed::live_policy::kMinAuditPairs + 2;
    resources.globals_valid_bytes = no_camera ? 0 : 16;
    resources.view_valid_bytes = no_camera ? 0 : 64;
    fixture.Bind();
    MovingBands(n, color, motion);
    if (hole) motion[WIDTH + 1][0] = std::numeric_limits<float>::quiet_NaN();
    if (empty) for (auto& v : motion) v[0] = std::numeric_limits<float>::quiet_NaN();
    context->UpdateSubresource(resources.inputs[1].Get(), 0, nullptr, color.data(), WIDTH * 4, 0);
    context->UpdateSubresource(texture.Get(), 0, nullptr, motion.data(), WIDTH * 8, 0);
    const auto original_calls = calls;
    scene::OnPresent(context, pass.frame.sequence - 1, pass.frame.epoch, true, takeover || !with_depth, Evaluate, Retire,
                     {}, 0, false, nullptr, {}, needs_motion);
    if (attachment) {
      namespace graph = feed::discovery;
      std::lock_guard lock(graph::window.mutex);
      bool reuse = false;
      Check(graph::Start(context, pass.frame, &reuse, true, 0), "open the depth picker");
      auto& source = graph::window.tracker->depth_source;
      const feed::Surface plane{.id = feed::internal::SurfaceId(attachment.Get()), .width = WIDTH, .height = HEIGHT,
                                .format = DXGI_FORMAT_D32_FLOAT, .kind = feed::Kind::DEPTH, .depth_stencil = true};
      source.Bind(plane, attachment, pass.frame);
      source.Draw(plane, graph::policy::kMinSceneDraws, true, true,
                  graph::policy::RegionOf(16, 8, WIDTH / 2, HEIGHT / 2, WIDTH, HEIGHT, true));
      source.Overwrite(context, plane.id, nullptr, true);
    }
    const bool replaced = scene::OnPass(context, pass, resources);
    const bool expected = takeover && next_result == sr::DispatchResult::SUCCESS && pass.graph.stretch == feed::Stretch::NONE;
    Check(replaced == expected && calls == original_calls + unsigned(takeover),
          "only a successful generic edit replaces the game call");
    if (force_no_camera) {
      namespace graph = feed::discovery;
      feed::Pass camera{.frame = pass.frame, .index = pass.index + 1};
      feed::Resources camera_resources;
      camera_resources.outputs[0] = resources.outputs[0];
      {
        std::lock_guard lock(graph::window.mutex);
        bool reuse = false;
        Check(graph::Start(context, pass.frame, &reuse, false, 0), "open camera marker after TAA");
        auto& source = graph::window.tracker->unity;
        source = std::make_unique<graph::UnitySceneSource>();
        source->Begin({.motion = true, .scene_sr = true});
        source->saved = source->color.Save(context, pass.inputs[1], resources.inputs[1].Get());
        source->paired = source->velocity.Save(context, pass.inputs[3], texture.Get());
        Check(source->paired && source->CameraPass(camera, camera_resources), "paired camera marker");
      }
      // A fresh unscoped audit reads the legacy hint once, even when its
      // first image cannot yet supply usable vectors to the camera.
      static unsigned reads;
      reads = 0;
      const auto previous = discovery_gate::exchange_motion_reading;
      discovery_gate::exchange_motion_reading = [](uint32_t, discovery_gate::MotionReading* read,
                                                    const discovery_gate::MotionReading*) noexcept {
        if (read) ++reads;
      };
      const bool camera_write = scene::OnPass(context, camera, camera_resources);
      discovery_gate::exchange_motion_reading = previous;
      const auto& window = scene::internal::window;
      Check(!camera_write && window.camera_stream && window.stream && calls == original_calls + unsigned(takeover)
                && window.camera_stream->fields.motion == window.stream->fields.motion
                && window.camera_stream->fields.coverage == window.stream->fields.coverage
                && window.camera_stream->fields.depth == window.stream->fields.depth
                && !window.camera_stream->fields.jitter_known && reads == unsigned(!expected),
            "only a delivered TAA shares its M and mask before camera learning, without a second SR write");
      graph::Reset();
    }
    Check(scene::QualifyDisplay(context, pass.frame.sequence, pass.frame.epoch, {}, DisplayOf(pass))
              != scene::DisplayStatus::UNRELATED
          && !scene::TemporalActivity(context, pass.frame.sequence, pass.frame.epoch, {}),
          "motion learning and guide delivery leave Present SR available");
    if (pass.inputs[3].motion_encoding.Direct()) {
      const auto prior = scene::Snapshot();
      const auto fields = scene::Read(context, pass.frame.sequence, pass.frame.epoch);
      const auto again = scene::Read(context, pass.frame.sequence, pass.frame.epoch);
      const auto after = scene::Snapshot();
      Check(fields && fields->motion && fields->coverage && again && again->motion == fields->motion
                && after.motion_deliveries == prior.motion_deliveries + 1
                && after.motion_checks == prior.motion_checks && after.motion_receipts == prior.motion_receipts
                && !after.native_pixels && !after.reconstructed_pixels && !after.unknown_pixels,
            "one direct delivery for two readers, without a poll or stale pixel counts");
      return fields;
    }
    if (immediate) {
      auto fields = scene::Read(context, pass.frame.sequence, pass.frame.epoch);
      Check(fields && fields->motion && fields->discovered_motion && fields->coverage,
            "a dense current decode does not wait for a coverage counter");
      return fields;
    }
    const D3D11_BOX box{0, 0, 0, 1, 1, 1};
    context->CopySubresourceRegion(sync.Get(), 0, 0, 0, 0, texture.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(sync.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "finish test commands");
    context->Unmap(sync.Get(), 0);
    const auto frame = pass.frame.sequence;
    Check(!scene::Read(context, frame + 1, pass.frame.epoch), "wrong sequence cannot claim motion");
    bool delivered = false;
    bool usable = false;
    auto fields = scene::Read(context, frame, pass.frame.epoch, &delivered, &usable);
    Check(delivered == expected, "Present receives the generic handoff for this frame only");
    if (takeover) {
      Check(private_request && fields && fields->color && fields->motion && fields->depth,
            "generic edit uses normalized guides and a private pre-TAA picture");
      D3D11_TEXTURE2D_DESC sample{};
      sync->GetDesc(&sample);
      sample.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      ComPtr<ID3D11Texture2D> result;
      Check(SUCCEEDED(device->CreateTexture2D(&sample, nullptr, &result)), "private result readback");
      context->CopySubresourceRegion(result.Get(), 0, 0, 0, 0, resources.outputs[0].Get(), 0, &box);
      Check(SUCCEEDED(context->Map(result.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "read generic output");
      const auto red = *static_cast<const uint16_t*>(mapped.pData);
      context->Unmap(result.Get(), 0);
      Check(red == (expected ? 0x3c00 : 0x4000), "no partial SDK write escaped a failed handoff");
    }
    if (fields && fields->depth) saw_depth = true;
    if (fields && fields->motion) {
      const auto stats = scene::Snapshot();
      Check(!empty && needs_motion && usable && fields->discovered_motion && fields->coverage
                && stats.native_pixels == WIDTH * HEIGHT - UINT(hole) && stats.unknown_pixels == UINT(hole),
            "the ordinary reader retains the known velocity and actual mask");
      if (no_camera) {
        Check(!stats.convention_known && !fields->jitter_known && !fields->camera_known
                  && (takeover ? fields->color && delivered : !fields->color && !delivered),
              "the missing phase remains unknown without rejecting usable M/D");
        without_camera = true;
      }
      Check(scene::Read(context, frame, pass.frame.epoch) && scene::Snapshot().motion_checks == stats.motion_checks,
            "a second reader shares the same ticket");
      saw_motion |= stats.convention_known && stats.raw_includes_jitter
                    && fields->jitter_known && fields->previous_jitter_known;
    }
    return fields;
  };
  UINT n = 0;
  for (; n < 240 && !saw_motion; ++n) {
    const auto fields = draw(n, false, true);
    if (with_depth && !unknown_pair_tested && fields && fields->motion && fields->depth && !fields->jitter_known) {
      const auto saved_width = render_width, saved_height = render_height;
      render_width = WIDTH;
      render_height = HEIGHT;
      takeover = force_no_camera = true;
      next_result = sr::DispatchResult::SUCCESS;
      const auto before = scene::Snapshot().commits;
      const auto native_pair = draw(++n, false, true);
      Check(native_pair && !native_pair->jitter_known && scene::Snapshot().commits == before + 1,
            "phase-free motion and real depth reach an actual temporal mock SR dispatch without declared jitter");
      auto camera = *native_pair;
      const auto depth = camera.depth;
      camera.motion.Reset();
      camera.coverage.Reset();
      auto prior = *native_pair;
      --prior.frame.sequence;
      scene::internal::CompleteCurrentGuides(camera, prior);
      Check(!camera.motion, "do not borrow a different application frame");
      scene::internal::CompleteCurrentGuides(camera, *native_pair);
      Check(camera.motion == native_pair->motion && camera.coverage == native_pair->coverage
                && camera.depth == depth && !camera.jitter_known,
            "camera receives the actual current normalized M and mask without replacing its own D or inventing phase");
      camera.depth.Reset();
      scene::internal::CompleteCurrentGuides(camera, *native_pair);
      Check(camera.depth == depth, "the other producer can independently complete D");
      takeover = false;
      draw(++n, false, true);
      force_no_camera = false;
      render_width = saved_width;
      render_height = saved_height;
      unknown_pair_tested = true;
    }
  }
  Check(!with_depth || unknown_pair_tested, "exercise a valid M/D pair with unknown jitter");
  const auto learned = scene::Snapshot();
  if (!saw_motion) {
    std::fprintf(stderr, "graph history=%u jitter=%u motion=%u convention=%u checks=%llu receipts=%llu\n",
                 learned.camera_frames, learned.jitter_period, learned.audit_pairs, learned.convention_votes,
                 static_cast<unsigned long long>(learned.motion_checks), static_cast<unsigned long long>(learned.motion_receipts));
  }
  Check(without_camera && saw_motion && saw_depth == with_depth && learned.motion_deliveries > before.motion_deliveries,
        "masked motion reaches Present before the phase convention, with or without a depth SRV");
  if (!with_depth) {
    // The next pass still has no depth SRV. The shared pre-clear image
    // arrives after learning the motion and must not reset its history.
    D3D11_TEXTURE2D_DESC shape{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
                              .Format = DXGI_FORMAT_D32_FLOAT, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_DEPTH_STENCIL};
    std::vector<float> z(WIDTH * HEIGHT, .125f);
    for (UINT y = 8; y < 8 + HEIGHT / 2; ++y) std::fill_n(&z[y * WIDTH + 16], WIDTH / 2, .75f);
    const D3D11_SUBRESOURCE_DATA raw{z.data(), WIDTH * 4u};
    Check(SUCCEEDED(device->CreateTexture2D(&shape, &raw, &attachment)), "saved DSV input");
    const auto saved_width = render_width, saved_height = render_height;
    render_width = WIDTH;
    render_height = HEIGHT;
    takeover = true;
    next_result = sr::DispatchResult::SUCCESS;
    const auto combined = draw(n++, false, true);
    Check(combined && combined->motion && combined->depth && combined->depth_id == feed::internal::SurfaceId(attachment.Get())
          && scene::Snapshot().camera_pair && !feed::discovery::window.tracker->depth_source.image.decoded,
          "a DSV completes the motion-only temporal pass in its existing dispatch");
    shape.Format = DXGI_FORMAT_R32_FLOAT;
    shape.BindFlags = 0;
    shape.Usage = D3D11_USAGE_STAGING;
    shape.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> read;
    Check(SUCCEEDED(device->CreateTexture2D(&shape, nullptr, &read)), "combined TAA depth staging");
    context->CopyResource(read.Get(), combined->depth.Get());
    D3D11_MAPPED_SUBRESOURCE map{};
    Check(SUCCEEDED(context->Map(read.Get(), 0, D3D11_MAP_READ, 0, &map)), "inspect TAA depth");
    const auto* first = static_cast<const float*>(map.pData);
    Check(first[0] == .75f && first[(HEIGHT - 1) * map.RowPitch / 4 + WIDTH - 1] == .75f,
          "the saved viewport covers the whole temporal input");
    context->Unmap(read.Get(), 0);
    render_width = saved_width;
    render_height = saved_height;
    feed::discovery::Reset();
    scene::Reset();
    return;
  }
  const auto sparse = draw(n++, true, true);
  Check(sparse && sparse->depth && sparse->motion && sparse->coverage && scene::Snapshot().unknown_pixels == 1,
        "one invalid pixel leaves the masked vectors and depth available to other consumers");
  const auto empty = draw(n++, false, true, false, true);
  Check(empty && empty->depth && !empty->motion && !empty->coverage && scene::Snapshot().unknown_pixels == WIDTH * HEIGHT,
        "an entirely invalid motion field leaves depth intact");
  const auto recovered = draw(n++, false, true);
  Check(recovered && recovered->motion && recovered->depth, "coverage recovery uses the new base");
  draw(n++, false, true, true);
  const auto saved_width = render_width, saved_height = render_height;
  render_width = WIDTH;
  render_height = HEIGHT;
  takeover = true;
  next_result = sr::DispatchResult::SUCCESS;
  const auto committed = scene::Snapshot().commits;
  draw(n++, false, true);
  Check(reset && scene::Snapshot().commits == committed + 1, "enter generic TAA with a fresh SR history");
  next_result = sr::DispatchResult::FAILED;
  draw(n++, false, true);
  Check(!reset && scene::Snapshot().commits == committed + 1, "failed generic edit does not count as delivery");
  next_result = sr::DispatchResult::SUCCESS;
  draw(n++, false, true);
  Check(reset && scene::Snapshot().commits == committed + 2, "resume after a failed edit with a reset");
  const auto misses = scene::Snapshot().undelivered;
  pass.graph.stretch = feed::Stretch::RESAMPLE;
  draw(n++, false, true);
  Check(!reset && scene::Snapshot().commits == committed + 2, "the original TAA owns its smaller output");
  pass.graph.stretch = feed::Stretch::NONE;
  draw(n++, false, true);
  Check(reset && scene::Snapshot().commits == committed + 3 && scene::Snapshot().undelivered == misses + 1,
        "missing stretch expires at Present, never vetoes or carries a stale image into the next frame");
  render_width = saved_width;
  render_height = saved_height;
  takeover = false;
  const auto checks = scene::Snapshot().motion_checks;
  const auto depth_only = draw(n++, false, false);
  Check(depth_only && depth_only->depth && !depth_only->motion && scene::Snapshot().motion_checks == checks,
        "depth-only demand retains verified row order without dispatching motion");
  draw(n++, true, true);
  Check(scene::Snapshot().unknown_pixels == 1, "a sampled mask precedes the direct field");
  pass.inputs[3].motion_encoding = {discovery_gate::MotionEncoding::Basis::UV};
  draw(n++, false, true);
  scene::Reset();
  std::puts("PASS DX11 graph, motion convention, masked vectors, empty field and recovery");
}

void CheckDisplayProof(ID3D11DeviceContext* context) {
  using Status = scene::DisplayStatus;
  scene::ue4::test::Fixture source;
  Check(source.SetupEngine(context, false, false), "create inferred display fixture");
  const auto& pass = source.pass;
  for (unsigned n = 1; n <= 5; ++n) {
    Check(source.Advance(pass.frame.sequence % 2 ? .5f : .25f), "advance display history");
    const auto& frame = pass.frame;
    scene::OnPresent(context, frame.sequence - 1, frame.epoch, true, false, nullptr, nullptr);
    Check(!scene::OnPass(context, pass, source.resources), "guide-only pass cannot replace TAA");
    auto proof = DisplayOf(pass);
    Check(scene::QualifyDisplay(context, frame.sequence, frame.epoch, {.generation = frame.epoch + 1}, proof)
              == Status::UNRELATED, "another output cannot close or reset this stream");
    if (n == 3) ++proof.output_id;
    const auto status = scene::QualifyDisplay(context, frame.sequence, frame.epoch, {}, proof);
    if (n == 3) {
      Check(status == Status::UNAVAILABLE && !scene::TemporalActivity(context, frame.sequence, frame.epoch, {}),
            "same-frame display switch must discard inferred guides and cannot claim the temporal pass");
      continue;
    }
    bool continuous = false;
    bool delivered = true;
    Check(status == Status::READY && scene::Read(context, frame.sequence, frame.epoch, &delivered, &continuous)
          && continuous == (n == 2 || n == 5), "display rejection must reseed adjacent history");
    Check(!delivered && !scene::TemporalActivity(context, frame.sequence, frame.epoch, {}),
          "displayed game TAA does not deliver SR");
  }
  scene::Reset();
  source = {};
  Check(source.Setup(context), "create known pass");
  scene::OnPresent(context, pass.frame.sequence - 1, pass.frame.epoch, true, false, nullptr, nullptr);
  Check(!scene::OnPass(context, pass, source.resources)
        && scene::QualifyDisplay(context, pass.frame.sequence, pass.frame.epoch, {}, {}) == Status::READY
        && !scene::TemporalActivity(context, pass.frame.sequence, pass.frame.epoch, {}),
        "a known game pass can deliver guides without delivering SR");
  Check(source.Advance(.5f), "advance to an unrelated cropped pass");
  const float origin = 1.f;
  std::memcpy(source.resources.globals.data() + 24 * 16, &origin, sizeof(origin));
  source.Bind();
  scene::OnPresent(context, pass.frame.sequence - 1, pass.frame.epoch, true, false, nullptr, nullptr);
  Check(scene::ue4::Matches(pass) && !scene::OnPass(context, pass, source.resources)
        && scene::QualifyDisplay(context, pass.frame.sequence, pass.frame.epoch, {}, {}) == Status::UNAVAILABLE
        && !scene::TemporalActivity(context, pass.frame.sequence, pass.frame.epoch, {}),
        "an unrelated cropped pass with a known shader cannot suppress Present SR");
  scene::Reset();
}

}  // namespace

int main(int argc, char** argv) try {
  ComPtr<ID3D11DeviceContext> immediate;
  const bool hardware = dx11_scene_test::CreateDevice(argc, argv, 0, &device, &immediate);
  Check(fixture.Setup(immediate.Get()), "create synthetic temporal pass");
  auto& pass = fixture.pass;
  auto& resources = fixture.resources;
  D3D11_TEXTURE2D_DESC desc{};
  resources.outputs[0]->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> readback;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)), "staging target");

  sr::enabled = true;
  const auto present = [&](bool takeover = true) {
    scene::OnPresent(immediate.Get(), pass.frame.sequence - 1, pass.frame.epoch, true, takeover, Evaluate, Retire);
  };
  const auto advance = [&](bool takeover = true) {
    Check(fixture.Advance(pass.frame.sequence % 2 ? .5f : .25f), "exchange history and output");
    present(takeover);
  };
  const auto observe = [&](bool handled, uint64_t expected = 0x3c00ULL) {
    Check(scene::OnPass(immediate.Get(), pass, resources) == handled, "suppress only after handoff");
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11UnorderedAccessView> output;
    ComPtr<ID3D11ShaderResourceView> history;
    immediate->CSGetShader(&shader, nullptr, nullptr);
    immediate->CSGetUnorderedAccessViews(0, 1, &output);
    const auto history_slot = pass.input_count - 1;
    immediate->CSGetShaderResources(history_slot, 1, &history);
    Check(shader.Get() == fixture.shader.Get() && output.Get() == fixture.output.Get()
          && history.Get() == fixture.srvs[history_slot].Get(), "CS, output and history restored");
    immediate->CopyResource(readback.Get(), resources.outputs[0].Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(immediate->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "read committed color");
    for (uint32_t y = 0; y < desc.Height; ++y) {
      const auto* row = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
      for (uint32_t x = 0; x < desc.Width; ++x) {
        uint64_t rgba = 0;
        std::memcpy(&rgba, row + x * 8, 8);
        Check(rgba == (handled ? expected : 0x4000400040004000ULL), "expected writer or untouched UAV");
      }
    }
    immediate->Unmap(readback.Get(), 0);
  };

  present(false);
  observe(false);
  bool delivered = true, continuous = true;
  Check(!calls && scene::Read(immediate.Get(), 1, 1, &delivered, &continuous) && !delivered && !continuous
        && !scene::Read(immediate.Get(), 2, 1)
        && !scene::Read(immediate.Get(), 1, 2), "same-frame fields without takeover");
  advance();
  observe(false);
  Check(!calls, "first takeover frame learns history");
  scene::ue4::test::Fixture auxiliary;
  Check(auxiliary.Setup(immediate.Get()), "independent cropped UE4 target");
  const float origin = 1.f;
  std::memcpy(auxiliary.resources.globals.data() + 24 * 16, &origin, sizeof(origin));
  const auto cropped = [&](uint32_t index) {
    auto& other = auxiliary.pass;
    other.frame = pass.frame;
    other.qpc = pass.qpc + (index < pass.index ? -1 : 1);
    other.index = index;
    auxiliary.Bind();
    scene::ue4::Fields fields;
    Check(other.outputs[0].id != pass.outputs[0].id && scene::ue4::Matches(other)
          && !scene::ue4::ReadView(other, auxiliary.resources, &fields)
          && !scene::OnPass(immediate.Get(), other, auxiliary.resources),
          "matching shader on a separate cropped view stays with the game");
    fixture.Bind();
  };
  advance();
  pass.index = 2;
  cropped(1);
  observe(true);
  cropped(3);
  pass.index = 1;
  Check(calls == 1 && reset && private_request
        && scene::QualifyDisplay(immediate.Get(), 3, 1, {}, {}) == scene::DisplayStatus::READY
        && scene::Read(immediate.Get(), 3, 1, &delivered, &continuous) && delivered && continuous
        && !scene::Poll(immediate.Get(), 1), "direct DLAA delivery needs no GPU receipt");
  advance();
  next_result = sr::DispatchResult::FAILED;
  observe(false);
  Check(calls == 2 && !reset && private_request
        && scene::Read(immediate.Get(), 4, 1, &delivered, &continuous) && !delivered && continuous
        && !scene::TemporalActivity(immediate.Get(), 4, 1, {}),
        "failed SDK writes stay private while the guides remain continuous");
  advance();
  next_result = sr::DispatchResult::BYPASS;
  observe(false);
  Check(calls == 3 && reset && scene::Read(immediate.Get(), 5, 1, &delivered) && !delivered
        && !scene::TemporalActivity(immediate.Get(), 5, 1, {}), "bypass preserves the reset without claiming SR");
  advance();
  next_result = sr::DispatchResult::SUCCESS;
  observe(true);
  Check(calls == 4 && reset, "reset after bypass");
  Check(!scene::OnPass(immediate.Get(), pass, resources) && !scene::Read(immediate.Get(), pass.frame.sequence, 1)
        && retires == 1, "duplicate pass invalidates fields and history");
  advance();
  observe(false);
  advance();
  interrupt = true;
  observe(false);
  Check(calls == 5 && retires == 2 && !scene::Read(immediate.Get(), pass.frame.sequence, 1, &delivered, &continuous)
        && !delivered && !continuous,
        "reset during evaluation invalidates pending publication");
  interrupt = false;
  advance();
  observe(false);
  advance();
  const float wrong_phase = 0;
  std::memcpy(resources.view.data() + 126 * 16 + 8, &wrong_phase, sizeof(wrong_phase));
  fixture.Bind();
  observe(false);
  const auto conflict = scene::Read(immediate.Get(), pass.frame.sequence, pass.frame.epoch, nullptr, &continuous);
  Check(conflict && conflict->depth && !conflict->motion && !continuous, "contradictory b1 rejects motion");
  advance();
  const float wrong_ratio = 1;
  std::memcpy(resources.globals.data(), &wrong_ratio, sizeof(wrong_ratio));
  fixture.Bind();
  observe(false);
  const auto guides = scene::Read(immediate.Get(), pass.frame.sequence, pass.frame.epoch, nullptr, &continuous);
  Check(calls == 5 && guides && guides->motion && guides->depth && continuous,
        "exposure discontinuity rejects color reuse while preserving current motion and depth");
  const auto counts = scene::Snapshot();
  Check(counts.attempts == 5 && counts.commits == 2 && counts.failed == 1 && counts.bypassed == 1
        && counts.ambiguous == 1 && counts.undelivered == 1 && counts.stale_generation == 1
        && !counts.write_rejected, "dispatch and delivery counters");

  // A GPU-only b1 must not invent a CPU camera or feed placeholder exposure
  // into the SDK. Its motion needs the GPU's own camera and phase check.
  fixture.UseGpuView();
  advance(false);
  observe(false);
  advance(false);
  observe(false);
  const auto read = [&] {
    return scene::Read(immediate.Get(), pass.frame.sequence, pass.frame.epoch, &delivered, &continuous);
  };
#if defined(NR_NEXUS_DEV_CONTROL)
  // Exercise timing-dependent outcomes without racing a real GPU query.
  scene::ue4::PhaseCounts synthetic;
  synthetic.Record({.prepare_failed = true}, false);
  synthetic.Record({}, false);
  synthetic.Record({.queued = true, .poll = S_FALSE}, false);
  synthetic.Record({.queued = true, .poll = DXGI_ERROR_WAS_STILL_DRAWING}, false);
  synthetic.Record({.queued = true, .poll = E_FAIL}, false);
  Check(synthetic.checks == 5 && synthetic.prepare_failed == 1 && synthetic.not_queued == 1
        && synthetic.pending == 2 && synthetic.failed == 1 && !synthetic.verified && !synthetic.mismatch
        && !synthetic.invalid_view, "phase diagnostics distinguish queued and unavailable results");
  const auto first_phase = scene::Snapshot().ue4_phase;
#endif
  const auto gpu_fields = read();
  Check(calls == 5 && gpu_fields && !delivered && continuous && gpu_fields->motion && gpu_fields->depth
        && gpu_fields->coverage && !gpu_fields->color && !gpu_fields->camera_known
        && !gpu_fields->previous_jitter_known && !gpu_fields->pre_exposure_known
        && gpu_fields->history_pre_exposure_scale != 1.f, "GPU b1 preserves M/D and leaves CPU evidence unknown");
  advance(false);
  const auto saved_view = resources.view;
  std::memset(resources.view.data() + 123 * 16, 0, 16);
  fixture.Bind();
  observe(false);
  const auto invalid_camera = read();
  const auto repeated_read = read();
  Check(invalid_camera && invalid_camera->depth && !invalid_camera->motion && !invalid_camera->coverage
            && repeated_read && !repeated_read->motion, "a singular GPU view cannot deliver zero-filled motion to NR or FG");
  resources.view = saved_view;
  advance(false);
  observe(false);
  const auto recovered_camera = read();
  Check(recovered_camera && recovered_camera->motion && recovered_camera->depth, "fresh camera evidence restores motion");
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto recovered_phase = scene::Snapshot().ue4_phase;
  Check(recovered_phase.checks == first_phase.checks + 3 && recovered_phase.verified == first_phase.verified + 2
        && recovered_phase.invalid_view == first_phase.invalid_view + 1,
        "one phase outcome per frame even when two readers share a rejected field");
#endif
  // A valid packed zero is not a cleared texel. Preserve both the game
  // sample and a gap when no camera reprojection is possible.
  const D3D11_BOX pair{0, 0, 0, 2, 1, 1};
  const std::array<uint64_t, 2> pixels{0x7fff7fffull, 0};
  const std::array<uint64_t, 2> empty{};
  immediate->UpdateSubresource(resources.inputs[3].Get(), 0, &pair, pixels.data(), 16, 0);
  D3D11_TEXTURE2D_DESC cpu{.Width = 2, .Height = 1, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R8_UINT,
                          .SampleDesc = {1}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
  ComPtr<ID3D11Texture2D> mask;
  Check(SUCCEEDED(device->CreateTexture2D(&cpu, nullptr, &mask)), "object coverage readback");
  for (unsigned mode = 0; mode < 3; ++mode) {
    if (mode == 2) fixture.UseCpuView();
    advance(false);
    const auto prior_history = pass.inputs[5].id;
    const auto current_view = resources.view;
    if (mode == 0) pass.inputs[5].id = UINT64_MAX;
    else std::memset(resources.view.data() + 123 * 16, 0, 16);
    fixture.Bind();
    observe(false);
    auto objects = read();
    Check(objects && continuous && objects->motion && objects->coverage && objects->discovered_motion
              && objects->depth && !objects->color && !delivered,
          "an absent history or invalid CPU/GPU b1 retains the independent object plane");
    immediate->CopySubresourceRegion(mask.Get(), 0, 0, 0, 0, objects->coverage.Get(), 0, &pair);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(immediate->Map(mask.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "read object coverage");
    const auto* coverage = static_cast<const uint8_t*>(mapped.pData);
    Check(coverage[0] == 2 && !coverage[1], "encoded zero is known, cleared velocity without a camera is unknown");
    immediate->Unmap(mask.Get(), 0);
    pass.inputs[5].id = prior_history;
    resources.view = current_view;
  }
  std::puts("PASS UE4 explicit zero motion and sparse R8 survive an absent history and invalid CPU/GPU camera");
  immediate->UpdateSubresource(resources.inputs[3].Get(), 0, &pair, empty.data(), 16, 0);
  fixture.UseGpuView();
  advance(false);
  const uint64_t actual_history = pass.inputs[5].id;
  pass.inputs[5].id = UINT64_MAX;
  observe(false);
  Check(read() && !continuous && !delivered && calls == 5, "GPU b1 still requires adjacent history");
  pass.inputs[5].id = actual_history;
  fixture.UseCpuView();
  advance(false);
  observe(false);
  Check(read() && continuous && !delivered && calls == 5, "M/D continuity across CPU and GPU bindings");
  advance();
  observe(false);
  Check(read() && !continuous && !delivered && calls == 5, "takeover starts with a fresh history");
  advance();
  observe(true);
  Check(read() && continuous && delivered && calls == 6 && reset, "resume with confirmed exposure and a reset");

  // Exercise both indirect writers. The game uses the original t0 and
  // produces green while the mock always produces scene-linear red.
  const char original[] = R"hlsl(
Texture2D<float4> exposure : register(t0);
RWTexture2D<float4> history : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  history[tid.xy] = float4(0, exposure.Load(int3(0, 0, 0)).x, 0, 0);
}
)hlsl";
  ComPtr<ID3DBlob> code;
  Check(SUCCEEDED(D3DCompile(original, sizeof(original) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0,
                             &code, nullptr))
        && SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                 fixture.shader.ReleaseAndGetAddressOf()))
        && SUCCEEDED(fixture.shader->SetPrivateData(scene::feed::internal::SHADER_KEY, sizeof(pass.shader), &pass.shader)),
        "synthetic original TAA writer");
  ComPtr<ID3D11DeviceContext1> ranged;
  const UINT offset = 16, count = 16;
  Check(SUCCEEDED(immediate.As(&ranged)), "constant buffer ranges");
  ranged->CSSetConstantBuffers1(2, 1, fixture.view.GetAddressOf(), &offset, &count);
  constexpr uint64_t GREEN = 0x3c000000ULL;
  const auto red = [&] { return pass.frame.sequence % 2 ? 0x3400ULL : 0x3800ULL; };
  const auto receipt = [&](uint64_t sequence, bool accepted, bool displaced = false) {
    // observe() has synchronized a downstream copy, including the event.
    Check(!scene::Poll(immediate.Get(), pass.frame.epoch + 1), "foreign epoch cannot take a receipt");
    const auto item = scene::Poll(immediate.Get(), pass.frame.epoch);
    Check(item && item->valid && item->epoch == pass.frame.epoch && item->sequence == sequence
          && item->render_width == render_width && item->render_height == render_height
          && item->output_width == desc.Width && item->output_height == desc.Height
          && item->committed == accepted && item->display_rejected == displaced,
          "GPU writer and final display are separate facts about the recorded frame");
  };
  fixture.UseGpuView();
  advance();
  observe(true, red());
  cropped(2);
  Check(read() && !delivered && continuous && calls == 7 && reset && private_request
        && scene::Snapshot().commits == counts.commits + 1, "GPU submission alone never counts as delivery");
  receipt(pass.frame.sequence, true);
  Check(!scene::Poll(immediate.Get(), pass.frame.epoch) && scene::Snapshot().commits == counts.commits + 2,
        "only one GPU delivery receipt");
  ComPtr<ID3D11Buffer> restored;
  UINT first = 0, length = 0;
  ranged->CSGetConstantBuffers1(2, 1, &restored, &first, &length);
  Check(restored == fixture.view && first == offset && length == count, "restore unrelated ranged b2");
  advance();
  const auto rejected = pass.frame.sequence;
  std::memcpy(resources.view.data() + 126 * 16 + 8, &wrong_phase, sizeof(wrong_phase));
  fixture.Bind();
  observe(true, GREEN);
  Check(calls == 8 && !reset, "GPU previous jitter mismatch chooses original TAA");
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto previous_mismatches = scene::Snapshot().ue4_phase.mismatch;
#endif
  const auto phase_rejected = read();
  Check(phase_rejected && phase_rejected->depth && !phase_rejected->motion && !phase_rejected->coverage,
        "a rejected previous phase cannot escape through the present guides");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(scene::Snapshot().ue4_phase.mismatch == previous_mismatches + 1,
        "completed finite phase mismatch is distinct from a missing camera");
#endif
  advance();
  observe(true, GREEN);
  Check(calls == 9 && !reset, "do not publish contaminated history before noticing rejection");
  receipt(rejected, false);
  receipt(rejected + 1, false);
  advance();
  observe(true, red());
  Check(calls == 10 && reset, "GPU approval resumes only after reset");
  receipt(pass.frame.sequence, true);
  advance();
  std::memcpy(resources.globals.data(), &wrong_ratio, sizeof(wrong_ratio));
  fixture.Bind();
  observe(true, GREEN);
  Check(calls == 11 && !reset, "GPU exposure history mismatch chooses original TAA");
  receipt(pass.frame.sequence, false);
  advance();
  next_result = sr::DispatchResult::FAILED;
  observe(false);
  Check(reset && calls == 12 && !scene::Poll(immediate.Get(), 1), "failed private evaluation keeps original API call");
  next_result = sr::DispatchResult::SUCCESS;
  advance();
  observe(true, red());
  Check(calls == 13 && reset, "aborted handoff resets next evaluation");
  receipt(pass.frame.sequence, true);
  const auto end = scene::Snapshot();
  Check(end.conditional == 6 && end.original == 3 && end.commits == 6 && !end.invalid_receipts,
        "count completed writers separately from queued pairs");
  scene::Reset();

  // The game may never expose a CPU-readable b1. Prime its exposure from
  // the first GPU sample and exercise a full queue without polling.
  advance();
  observe(false);
  Check(read() && !continuous && calls == 13, "GPU-only warmup preserves original TAA");
  const auto first_pending = pass.frame.sequence + 1;
  for (uint32_t i = 0; i < 8; ++i) {
    advance();
    observe(true, red());
    Check(reset == (i == 0), "GPU-only stream accumulates with pending receipts");
  }
  advance();
  observe(false);
  Check(calls == 21, "full receipt queue preserves the original API call without entering the SDK");
  for (uint32_t i = 0; i < 8; ++i) receipt(first_pending + i, true);
  advance();
  observe(true, red());
  Check(calls == 22 && reset, "unsubmitted frame causes reset despite late successes");
  receipt(pass.frame.sequence, true);

  // Switch to a game-rendered half-resolution scene on the same output.
  // Keep the full readback so a render-size dispatch leaves a visible gap.
  const auto before_taau = scene::Snapshot();
  const auto next_frame = pass.frame.sequence + 1;
  const auto next_time = pass.qpc + 1000;
  fixture = {};
  render_width = 16;
  render_height = 12;
  Check(fixture.SetupTaau(immediate.Get(), render_width, render_height, desc.Width, desc.Height),
        "create lower-resolution TAAU pass");
  if (next_frame % 2 == 0) Check(fixture.Advance(.5f), "align synthetic jitter phase");
  pass.frame.sequence = next_frame;
  pass.qpc = next_time;
  Check(SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                 fixture.shader.ReleaseAndGetAddressOf()))
        && SUCCEEDED(fixture.shader->SetPrivateData(scene::feed::internal::SHADER_KEY, sizeof(pass.shader), &pass.shader)),
        "synthetic original TAAU writer");
  fixture.Bind();
  present();
  observe(false);
  Check(read() && !continuous && calls == 22, "render-size change warms up instead of recycling history");
  advance();
  observe(true);
  Check(read() && delivered && private_request && reset && calls == 23, "direct SR uses active render extent");
  fixture.UseGpuView();
  advance();
  observe(true, red());
  Check(read() && !delivered && continuous && private_request && reset && calls == 24, "conditional SR handoff");
  receipt(pass.frame.sequence, true);
  advance();
  std::memcpy(resources.view.data() + 126 * 16 + 8, &wrong_phase, sizeof(wrong_phase));
  fixture.Bind();
  observe(true, GREEN);
  receipt(pass.frame.sequence, false);
  const auto taau = scene::Snapshot();
  Check(taau.upscaled_commits == before_taau.upscaled_commits + 2 && taau.render_width == render_width
        && taau.render_height == render_height && taau.output_width == desc.Width && taau.output_height == desc.Height
        && taau.last_sequence == pass.frame.sequence - 1 && calls == 25, "only confirmed SR writes count");
  advance();
  unbind_exposure = true;
  observe(false);
  unbind_exposure = false;
  const auto rejected_write = scene::Snapshot();
  Check(rejected_write.write_rejected == 1 && rejected_write.stale_generation == 1
        && rejected_write.last_write_failure == scene::ue4::WriteFailure::INPUT0
        && !scene::Poll(immediate.Get(), pass.frame.epoch), "lost t0 blocks write-back with an explicit reason");
  advance();
  pass.groups = {(render_width + 7) / 8, (render_height + 7) / 8, 1};
  observe(false);
  Check(!read() && calls == 26 && !scene::Poll(immediate.Get(), pass.frame.epoch),
        "render-size dispatch cannot cover the original TAAU output");
  const auto dispatch_calls = calls;
  const auto before_ownership = scene::Snapshot();
  scene::Reset();
  CheckNativePair();
  fixture = {};
  render_width = 32;
  render_height = 24;
  Check(fixture.Setup(immediate.Get()), "new native SR stream");
  const auto identity = [](IUnknown* object) {
    return reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(object));
  };
  const uintptr_t primary[]{identity(resources.inputs[0].Get())};
  const uintptr_t second[]{identity(resources.inputs[1].Get())};
  const auto adapter = identity(device.Get());
  rate::RegisterPresentOutput(1, adapter, 1, primary);
  rate::RegisterPresentOutput(2, adapter, 2, second);
  const auto output = rate::FindPresentOutput(adapter, primary[0]);
  rate::BindNativeOutput(output, 9, 0, 7, {.back_buffer = primary[0], .index = 7, .observed_ns = rate::NowNs()});
  Check(rate::HasNativeApplicationTags(output) && !rate::NativeMode(output)
            && !rate::ReadGameInputBinding(output.swapchain, rate::NowNs()).HasCandidate(),
        "a shared SDK backbuffer tag does not assign the game an FG writer");
  pass.frame.epoch = output.generation;
  const auto before_sequence = pass.frame.sequence;
  const auto scoped_present = [&](bool needs_fields = true, bool blocked = false) {
    Check(fixture.Advance(pass.frame.sequence % 2 ? .5f : .25f), "advance upstream stream");
    scene::OnPresent(immediate.Get(), pass.frame.sequence - 1, output.generation, needs_fields, true,
                     Evaluate, Retire, output, rate::NowNs(), blocked, [](const rate::OutputIdentity& route) {
                       // The owner runs outside the observation lock.
                       static_cast<void>(scene::Snapshot());
                       return rate::NativeMode(route).value_or(0) != 0;
                     });
  };
  scoped_present();
  const auto peer = rate::FindPresentOutput(adapter, second[0]);
  Check(!scene::PeerPresent(immediate.Get(), output, 0, true)
            && !scene::PeerPresent(immediate.Get(), peer, 0, true)
            && scene::PeerPresent(immediate.Get(), peer, 0, false),
        "an empty search yields to a new reader, a passive peer never resets the owner");
  observe(false);
  scoped_present();
  Check(scene::PeerPresent(immediate.Get(), peer, 0, true)
            && !scene::PeerPresent(immediate.Get(), peer, rate::NowNs(), true),
        "a second output preserves this interval and can resume after the previous owner stops presenting");
  scene::ObserveUpstream(immediate.Get(), sr::Source::TEMPORAL, resources.inputs[0].Get());
  scene::ObserveUpstream(immediate.Get(), sr::Source::FFX, nullptr);
  scene::ObserveUpstream(immediate.Get(), sr::Source::NATIVE, resources.inputs[2].Get());
  Check(!scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, output),
        "a missing target and an unbound SDK intermediate cannot claim the displayed scene");
  scene::ObserveUpstream(immediate.Get(), sr::Source::NATIVE, resources.inputs[1].Get());
  ComPtr<ID3D11DeviceContext> other;
  ComPtr<ID3D11Device> other_device;
  if (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) {
    Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                      D3D11_SDK_VERSION, &other_device, nullptr, &other)), "other immediate context");
  } else {
    Check(SUCCEEDED(device->CreateDeferredContext(0, &other)), "other context");
  }
  scene::ObserveUpstream(other.Get(), sr::Source::FFX, resources.inputs[0].Get());
  observe(true);
  Check(calls == 27 && reset, "a passive SDK tag, unrelated output, context and own calls cannot block TAA");
  scoped_present();
  scene::ObserveUpstream(immediate.Get(), sr::Source::NATIVE, resources.inputs[0].Get());
  Check(scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, output)
        && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence + 1, pass.frame.epoch, output)
        && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch + 1, output)
        && !scene::TemporalActivity(other.Get(), pass.frame.sequence, pass.frame.epoch, output)
        && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}),
        "SDK activity belongs to the current output and immediate context");
  observe(false);
  Check(read() && !delivered && continuous && calls == 27, "native SR wins, missing guides still decoded");
  scoped_present();
  observe(false);
  Check(calls == 27 && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, output),
        "the previous provider interval protects takeover without claiming the current Present");
  scoped_present();
  observe(true);
  Check(calls == 28 && reset, "stopped upstream expires and resets SR history");
  scene::ObserveUpstream(immediate.Get(), sr::Source::FFX, resources.inputs[0].Get());
  scoped_present(false);
  observe(false);
  Check(!read() && calls == 28, "late SDK delivery on this output blocks takeover without any guide capture");
  scoped_present();
  observe(false);
  scoped_present();
  upstream_during_evaluate = true;
  observe(false);
  upstream_during_evaluate = false;
  Check(read() && !delivered && calls == 29, "upstream arrival prevents private output publication");
  const auto prior_decodes = scene::Snapshot().decoded;
  scoped_present(false, true);
  observe(false);
  Check(!read() && scene::Snapshot().decoded == prior_decodes, "complete native pair requires no discovery");
  scoped_present(true, true);
  observe(false);
  Check(read() && !delivered && calls == 29 && scene::Snapshot().decoded == prior_decodes + 1,
        "partial pair resumes discovery on the next pass while takeover is blocked");
  scoped_present();
  rate::ObserveNativeOptions(9, 1, 1, 2);
  observe(false);
  Check(read() && !delivered && calls == 29, "native FG activation between Present and TAA retains ownership");
  rate::ObserveNativeOptions(9, 1, 0, 1);
  scoped_present();
  observe(true);
  Check(calls == 30 && reset, "native FG exit allows recovery");
  scoped_present();
  fg_during_evaluate = true;
  observe(false);
  fg_during_evaluate = false;
  Check(read() && !delivered && calls == 31, "native FG taking ownership during evaluation blocks delivery");
  rate::ObserveNativeOptions(9, 1, 0, 1);
  scoped_present();
  rate::RegisterPresentOutput(1, adapter, 1, primary);
  observe(false);
  Check(calls == 31, "recreated output invalidates the original scope");
  const auto after_ownership = scene::Snapshot();
  const auto attempts = after_ownership.attempts - before_ownership.attempts;
  const auto commits = after_ownership.commits - before_ownership.commits;
  const auto yielded = after_ownership.undelivered - before_ownership.undelivered;
  const auto skipped = pass.frame.sequence - before_sequence - attempts;
  Check(attempts == calls - dispatch_calls && attempts == 5 && commits == 3 && yielded == 2 && skipped == 9,
        "upstream attempts, suppressed evaluations and publication decisions");
  scene::Reset();
  rate::DestroyPresentOutput(1);
  rate::DestroyPresentOutput(2);

  {
    const auto start = calls;
    discovery_gate::SetEnabled(false);
    advance();
    observe(false);
    Check(!read() && calls == start, "disabled discovery leaves the game's temporal pass untouched");
    discovery_gate::SetEnabled(true);
    advance();
    observe(false);
    Check(read() && !continuous && !delivered
          && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}),
          "known game TAA leaves Present SR available while history warms");
    advance();
    toggle_during_evaluate = true;
    observe(false);
    toggle_during_evaluate = false;
    Check(!read() && calls == start + 1 && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}),
          "rapid toggle invalidates a private edit before write-back");
    advance();
    observe(false);
    Check(read() && !continuous && calls == start + 1, "a new discovery generation must seed its own history");
    advance();
    observe(true);
    Check(read() && delivered && reset && calls == start + 2, "takeover resumes only after adjacent fresh frames");
    scene::Reset();
  }

  // An unlisted shader needs both a proven temporal pass and a compatible
  // engine. Exercise both UE4 history slots through the production scheduler.
  constexpr engine::Result unreal{.id = engine::Id::UNREAL, .family = engine::Family::eUnreal4,
                                  .confidence = engine::Confidence::eKnown, .modules_complete = true};
  auto incompatible = unreal;
  incompatible.family = engine::Family::eUnreal5;
  for (bool stencil : {false, true}) {
    fixture = {};
    Check(fixture.SetupEngine(immediate.Get(), stencil, stencil) && !scene::ue4::KnownShader(pass.shader.crc32),
          "compile unlisted five-input TAA or six-input TAAU");
    desc.Width = pass.frame.width;
    desc.Height = pass.frame.height;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, readback.ReleaseAndGetAddressOf())), "engine staging target");
    const auto start = calls;
    const auto step = [&](engine::Result evidence, bool blocked = false, bool needs_fields = true, bool needs_motion = true) {
      Check(fixture.Advance(pass.frame.sequence % 2 ? .5f : .25f), "exchange discovered history");
      scene::OnPresent(immediate.Get(), pass.frame.sequence - 1, pass.frame.epoch, needs_fields, true,
                       Evaluate, Retire, {}, 0, blocked, nullptr, evidence, needs_motion);
    };
    step({});
    observe(false);
    step({});
    observe(false);
    Check(read() && continuous && !delivered && calls == start, "unknown engine cannot replace a matching pass");
    step(incompatible, false, false);
    observe(false);
    Check(!read() && calls == start, "known UE5 contradicts the UE4 decoder");
    for (int i = 0; i < 2; ++i) {
      step(unreal, false, true, false);
      observe(false);
      const auto depth_only = read();
      Check(depth_only && depth_only->depth && !depth_only->motion && !depth_only->color && !depth_only->coverage
            && !delivered && calls == start, "depth-only observation keeps game TAA and cannot publish motion");
    }
    step(unreal);
    observe(false);
    Check(read() && !continuous && !delivered, "identity change starts fresh history");
    step(unreal);
    observe(true);
    const auto direct = read();
    Check(direct && delivered && continuous && reset && private_request && calls == start + 1
          && direct->layout == pass.graph.layout && direct->shader_generation == pass.shader.generation
          && direct->history_id == pass.inputs[pass.graph.history].id, "confirmed engine and graph authorize direct SR");
    step(unreal, true);
    observe(false);
    Check(read() && continuous && !delivered && calls == start + 1, "upstream keeps ownership and still gets guides");
    step(unreal);
    observe(true);
    Check(reset && calls == start + 2, "upstream exit resets engine SR");
    step(unreal);
    pass.graph.accepted = false;
    observe(false);
    Check(!read() && calls == start + 2, "unproven graph cannot publish guides or write output");
    pass.graph.accepted = true;
    step(unreal);
    observe(false);
    Check(read() && !continuous, "missing pass breaks engine history");
    step(unreal);
    ++pass.graph.layout;
    observe(false);
    Check(read() && !continuous && calls == start + 2, "changed graph invalidates recycled history");
    step(unreal);
    const auto history = pass.graph.history;
    const auto saved_id = pass.inputs[history].id;
    pass.inputs[history].id = UINT64_MAX;
    observe(false);
    Check(read() && !continuous && calls == start + 2, "same layout with unrelated history cannot take over");
    pass.inputs[history].id = saved_id;
    step(unreal);
    std::memcpy(resources.view.data() + 126 * 16 + 8, &wrong_phase, sizeof(wrong_phase));
    fixture.Bind();
    observe(false);
    Check(read() && !continuous && calls == start + 2, "history identity cannot override a phase mismatch");
    step(unreal);
    observe(true);
    Check(reset && calls == start + 3, "new layout recovers on its own adjacent history");
    step(unreal);
    resources.globals[8] = std::byte{1};
    fixture.Bind();
    observe(false);
    const auto cut = read();
    Check(cut && cut->game_reset && cut->depth && cut->motion && cut->coverage && !cut->camera_known
              && !continuous && !delivered && calls == start + 3,
          "explicit cut keeps current object guides and original dispatch without carrying camera history");
    resources.globals[8] = std::byte{};
    step(unreal);
    observe(false);
    const auto after_cut = read();
    Check(after_cut && !after_cut->game_reset && !delivered && calls == start + 3, "first post-cut frame seeds new SR history");
    fixture.UseGpuView();
    step(unreal);
    observe(true, red());
    Check(read() && continuous && !delivered && private_request && reset && calls == start + 4,
          "GPU engine gate requires a delivery receipt");
    receipt(pass.frame.sequence, true);
    Check(!scene::Poll(immediate.Get(), pass.frame.epoch) && read() && !delivered,
          "one GPU confirmation without double-counting as a direct commit");
    const auto target = stencil ? sr::GameMode::NATIVE_AA : sr::GameMode::QUALITY;
    sr::requested_mode = static_cast<uint32_t>(target) + 1;
    step(unreal);
    observe(false);
    Check(!scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {})
          && scene::QualifyDisplay(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}, DisplayOf(pass))
                 == scene::DisplayStatus::READY, "a size rejection alone cannot identify the displayed pass");
    const auto mismatch = read();
    Check(mismatch && mismatch->color_size_rejected && !mismatch->color && mismatch->depth
              && !delivered && calls == start + 4 && !scene::Poll(immediate.Get(), pass.frame.epoch)
              && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}),
          "a different input size keeps game TAA and depth without claiming SR");
    sr::requested_mode = 0;
    step(unreal);
    observe(false);
    Check(read() && !delivered && calls == start + 4 && !scene::Poll(immediate.Get(), pass.frame.epoch),
          "the first GPU-only exposure after a skipped gate must seed the next frame without running SR");
    step(unreal);
    observe(true, red());
    Check(reset && calls == start + 5, "following game size resumes takeover with fresh history");
    auto displaced = DisplayOf(pass);
    ++displaced.output_id;
    Check(scene::QualifyDisplay(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}, displaced)
              == scene::DisplayStatus::UNAVAILABLE
          && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}),
          "a displaced conditional write cannot veto Present SR");
    receipt(pass.frame.sequence, true, true);
    Check(!scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}),
          "a delayed writer receipt cannot reclaim the rejected display");
    scene::Reset();
    fixture.UseCpuView();
    pass.graph.accepted = false;
    pass.ue4_program = stencil ? scene::feed::Ue4Program::TAAU : scene::feed::Ue4Program::TAA;
    step({});
    observe(false);
    Check(read() && !continuous && !delivered, "a directed UE4 pass still seeds its own history");
    step({});
    observe(true);
    Check(scene::QualifyDisplay(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}, {})
              == scene::DisplayStatus::READY, "a directed UE4 pass does not depend on a graph or engine hint");
    const auto directed = read();
    Check(directed && !directed->layout && directed->motion && directed->coverage && directed->depth
              && continuous && delivered && calls == start + 6, "receive the directed UE4 dispatch and its guides");
    step({});
    resources.globals[8] = std::byte{1};
    fixture.Bind();
    observe(false);
    const auto directed_cut = read();
    Check(directed_cut && directed_cut->game_reset && directed_cut->motion && directed_cut->coverage
              && !directed_cut->camera_known && !delivered, "read the current cut and retain masked object motion");
    pass.ue4_program = scene::feed::Ue4Program::NONE;
    step({});
    observe(false);
    Check(!read() && calls == start + 6, "an unlisted pass again needs observation after withdrawal");
    scene::Reset();
  }
  CheckIndependentDepth(immediate.Get());
  CheckBridgeSource(immediate.Get());
  CheckBridgeVelocity(immediate.Get());
  CheckCurrentMotion(immediate.Get());
  CheckAuditedMotion(immediate.Get(), false);
  CheckAuditedMotion(immediate.Get(), true);
  CheckDisplayProof(immediate.Get());
  {
    fixture = {};
    Check(fixture.SetupEngine(immediate.Get(), true, false, 145, true), "packed native TAA");
    fixture.UseGpuView();
    desc.Width = pass.frame.width;
    desc.Height = pass.frame.height;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, readback.ReleaseAndGetAddressOf())), "native TAA staging");
    const auto start = calls;
    const auto step = [&](bool packed, float alpha = 2.29f) {
      Check(fixture.Advance(), "advance native TAA history");
      if (packed) fixture.PackGaussian(alpha);
      scene::OnPresent(immediate.Get(), pass.frame.sequence - 1, pass.frame.epoch, true, true,
                       Evaluate, Retire, {}, 0, false, nullptr, unreal);
    };
    step(false);
    observe(false);
    Check(!read(), "a 26-register shader cannot use stale explicit phase bytes past its declaration");
    step(true);
    observe(false);
    Check(read() && !continuous && calls == start, "the first verified packed frame must seed history");
    step(true);
    observe(true);
    const auto native = read();
    Check(native && native->packed_globals && native->depth && native->motion && continuous && !delivered
          && calls == start + 1 && reset && private_request, "confirmed packed GPU view supplied motion and private SR");
    receipt(pass.frame.sequence, true);
    step(true);
    const float conflicting = -.5f / pass.graph.width;
    for (auto i : {30, 126}) std::memcpy(resources.view.data() + 16 * i, &conflicting, sizeof(conflicting));
    fixture.Bind();
    Check(scene::OnPass(immediate.Get(), pass, resources), "conditional game writer was not submitted");
    Check(scene::QualifyDisplay(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}, DisplayOf(pass))
              == scene::DisplayStatus::READY
          && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}),
          "a pending conditional writer cannot claim an SR delivery");
    immediate->CopyResource(readback.Get(), resources.outputs[0].Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(immediate->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "finish original packed TAA");
    immediate->Unmap(readback.Get(), 0);
    receipt(pass.frame.sequence, false);
    const auto rejected = read();
    Check(rejected && rejected->depth && !rejected->motion && !delivered
          && !scene::TemporalActivity(immediate.Get(), pass.frame.sequence, pass.frame.epoch, {}),
          "a GPU rejection retains valid depth without claiming SR");
    step(true, 2.f);
    observe(false);
    Check(!read() && calls == start + 2, "unverified filter must leave native TAA alone");
    scene::Reset();
  }
  std::puts("PASS DX11 unlisted UE4 TAA and TAAU engine evidence, fallback and recovery");
  std::puts("PASS DX11 upstream ownership, incomplete guides and recovery");
  std::printf("NR_RELEASE_PARITY scene-taa-dx11 upstream calls=%llu commits=%llu yielded=%llu skipped=%llu\n",
              static_cast<unsigned long long>(attempts), static_cast<unsigned long long>(commits),
              static_cast<unsigned long long>(yielded), static_cast<unsigned long long>(skipped));
  std::printf("PASS %s DX11 scene DLAA + TAAU, private output, GPU readback and retirement (mock SR)\n",
              hardware ? "NATIVE_GPU" : "WARP");
#if defined(NR_NEXUS_DEV_CONTROL)
  std::puts("PASS scene-taa-dx11 dev=1");
#else
  std::puts("PASS scene-taa-dx11 dev=0");
#endif
  std::printf("NR_RELEASE_PARITY scene-taa-dx11 dispatch calls=%u conditional=%llu original=%llu commits=%llu upscaled=%llu rejected=%llu stale=%llu\n",
              static_cast<unsigned>(dispatch_calls), static_cast<unsigned long long>(end.conditional),
              static_cast<unsigned long long>(end.original), static_cast<unsigned long long>(end.commits),
              static_cast<unsigned long long>(taau.upscaled_commits - before_taau.upscaled_commits),
              static_cast<unsigned long long>(rejected_write.write_rejected), static_cast<unsigned long long>(rejected_write.stale_generation));
  return 0;
} catch (const std::exception& error) {
  scene::Reset();
  std::fprintf(stderr, "FAIL: %s\n", error.what());
  return 1;
}
