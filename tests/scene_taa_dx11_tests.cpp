/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11_1.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>

#include "scene_ue4_fixture.hpp"
#include "sr/scene_dx11.hpp"

namespace {

using Microsoft::WRL::ComPtr;
namespace sr = renodx::addons::dlss5::sr;
namespace scene = sr::scene_dx11;
namespace rate = renodx::addons::dlss5::output_framerate;

scene::ue4::test::Fixture fixture;
ComPtr<ID3D11Device> device;
sr::DispatchResult next_result = sr::DispatchResult::SUCCESS;
uintptr_t active = 0;
unsigned calls = 0, retires = 0;
uint32_t render_width = 32, render_height = 24;
bool reset = false, private_request = false, interrupt = false, unbind_exposure = false;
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
  const auto complete = [&](bool camera_required = false) {
    return scene::CompletePair(candidate, 32, 24, true, true, camera_required, 10);
  };
  Check(complete() && !scene::CompletePair(candidate, 32, 24, false, true, false, 10)
        && !scene::CompletePair(candidate, 32, 25, true, true, false, 10), "single matching view and extent");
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
  Check(!complete(true) && complete(), "missing camera for FG");
  candidate.streamline_camera = &camera;
  Check(complete(true), "confirmed same-frame camera");
  camera.confirmed = false;
  Check(!complete(true), "unconfirmed camera");
  camera.confirmed = true;
  camera.pending_write = true;
  Check(!complete(true), "concurrent camera replacement");
  camera.pending_write = false;
  camera.captured_ns = 10;
  Check(!complete(true), "previous camera");
  camera.captured_ns = 15;
  camera.constants->jitter_x = 0;
  Check(!complete(true), "camera raster phase mismatch");
  candidate.contract.frame_reset = true;
  Check(!complete(), "discontinuous native history");
  candidate.contract.frame_reset = false;
  candidate.standalone_only = true;
  Check(!complete(), "private FG guides cannot suppress NR discovery");
  candidate.standalone_only = false;
  candidate.contract.has_jitter = false;
  Check(!complete(), "missing temporal phase");
  candidate.contract.has_jitter = true;
  candidate.contract.jitter_y = std::numeric_limits<float>::quiet_NaN();
  Check(!complete(), "invalid jitter");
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
      && frame.output_width == 32 && frame.output_height == 24 && frame.frame_time_ms > 0
      && frame.mv_scale_x == render_width && frame.mv_scale_y == render_height && !frame.motion_jittered && frame.motion_low_res
      && frame.depth_inverted && frame.hdr && frame.auto_exposure && !frame.exposure.resource
      && frame.pre_exposure == (fixture.resources.constants_valid ? (fixture.pass.frame.sequence % 2 ? .25f : .5f) : 1.f)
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
  if (upstream_during_evaluate) scene::ObserveUpstream(frame.immediate, sr::Source::NATIVE, nullptr);
  if (fg_during_evaluate) rate::ObserveNativeOptions(9, 1, 1, 2);
  return next_result;
}

}  // namespace

int main() try {
  ComPtr<ID3D11DeviceContext> immediate;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                    D3D11_SDK_VERSION, &device, nullptr, &immediate)), "WARP device");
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
    immediate->CSGetShaderResources(5, 1, &history);
    Check(shader.Get() == fixture.shader.Get() && output.Get() == fixture.output.Get()
          && history.Get() == fixture.srvs[5].Get(), "CS, u0 and t5 restored");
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
  advance();
  observe(true);
  Check(calls == 1 && reset && private_request
        && scene::Read(immediate.Get(), 3, 1, &delivered, &continuous) && delivered && continuous,
        "isolated DLAA request and initial reset");
  advance();
  next_result = sr::DispatchResult::FAILED;
  observe(false);
  Check(calls == 2 && !reset && private_request
        && scene::Read(immediate.Get(), 4, 1, &delivered, &continuous) && !delivered && continuous,
        "failed SDK writes stay private while the guides remain continuous");
  advance();
  next_result = sr::DispatchResult::BYPASS;
  observe(false);
  Check(calls == 3 && reset, "reset after failed dispatch");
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
  advance();
  const float wrong_ratio = 1;
  std::memcpy(resources.globals.data(), &wrong_ratio, sizeof(wrong_ratio));
  fixture.Bind();
  observe(false);
  Check(calls == 5, "recycled output alone cannot override a jitter or exposure discontinuity");
  const auto counts = scene::Snapshot();
  Check(counts.attempts == 5 && counts.commits == 2 && counts.failed == 1 && counts.bypassed == 1
        && counts.ambiguous == 1 && counts.undelivered == 1 && counts.stale_generation == 1
        && !counts.write_rejected, "dispatch and delivery counters");

  // A GPU-only b1 must not invent a CPU camera or feed placeholder exposure
  // into the SDK. The b0 phase and game history still authorize reading M/D.
  fixture.UseGpuView();
  advance(false);
  observe(false);
  advance(false);
  observe(false);
  const auto read = [&] {
    return scene::Read(immediate.Get(), pass.frame.sequence, pass.frame.epoch, &delivered, &continuous);
  };
  const auto gpu_fields = read();
  Check(calls == 5 && gpu_fields && !delivered && continuous && gpu_fields->motion && gpu_fields->depth
        && gpu_fields->coverage && !gpu_fields->color && !gpu_fields->camera_known
        && !gpu_fields->previous_jitter_known && !gpu_fields->pre_exposure_known
        && gpu_fields->history_pre_exposure_scale != 1.f, "GPU b1 preserves M/D and leaves CPU evidence unknown");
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
  const auto receipt = [&](uint64_t sequence, bool accepted) {
    // observe() has synchronized a downstream copy, including the event.
    Check(!scene::Poll(immediate.Get(), pass.frame.epoch + 1), "foreign epoch cannot take a receipt");
    const auto item = scene::Poll(immediate.Get(), pass.frame.epoch);
    Check(item && item->valid && item->epoch == pass.frame.epoch && item->sequence == sequence
          && item->render_width == render_width && item->render_height == render_height
          && item->output_width == desc.Width && item->output_height == desc.Height
          && item->committed == accepted, "GPU decision belongs to the recorded frame");
  };
  fixture.UseGpuView();
  advance();
  observe(true, red());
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
  observe(false);
  scoped_present();
  scene::ObserveUpstream(immediate.Get(), sr::Source::TEMPORAL, nullptr);
  scene::ObserveUpstream(immediate.Get(), sr::Source::NATIVE, resources.inputs[1].Get());
  ComPtr<ID3D11DeviceContext> other;
  Check(SUCCEEDED(device->CreateDeferredContext(0, &other)), "other context");
  scene::ObserveUpstream(other.Get(), sr::Source::FFX, nullptr);
  observe(true);
  Check(calls == 27 && reset, "unrelated output, context and own SDK calls cannot block");
  scoped_present();
  scene::ObserveUpstream(immediate.Get(), sr::Source::NATIVE, resources.inputs[0].Get());
  observe(false);
  Check(read() && !delivered && continuous && calls == 27, "native SR wins, missing guides still decoded");
  scoped_present();
  observe(false);
  Check(calls == 27, "last application interval guards providers that run after TAA");
  scoped_present();
  observe(true);
  Check(calls == 28 && reset, "stopped upstream expires and resets SR history");
  scene::ObserveUpstream(immediate.Get(), sr::Source::FFX, nullptr);
  scoped_present(false);
  observe(false);
  Check(!read() && calls == 28, "late offscreen SDK call blocks takeover without any guide capture");
  scoped_present();
  observe(false);
  scoped_present();
  upstream_during_evaluate = true;
  observe(false);
  upstream_during_evaluate = false;
  Check(read() && !delivered && calls == 29, "upstream arrival prevents private output publication");
  scoped_present(false, true);
  observe(false);
  Check(!read(), "complete native pair requires no discovery");
  scoped_present(true, true);
  observe(false);
  Check(read() && !delivered && calls == 29, "partial pair keeps discovery while takeover is blocked");
  scoped_present();
  rate::BindNativeOutput(output, 9);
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
  std::puts("PASS DX11 upstream ownership, incomplete guides and recovery");
  std::printf("NR_RELEASE_PARITY scene-taa-dx11 upstream calls=%llu commits=%llu yielded=%llu skipped=%llu\n",
              static_cast<unsigned long long>(attempts), static_cast<unsigned long long>(commits),
              static_cast<unsigned long long>(yielded), static_cast<unsigned long long>(skipped));
  std::puts("PASS WARP DX11 scene DLAA + TAAU, private output, GPU readback and retirement (mock SR)");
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
