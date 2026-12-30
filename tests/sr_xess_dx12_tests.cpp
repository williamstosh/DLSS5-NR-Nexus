/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <include/reshade.hpp>

#include <cstdio>

#include "addons/dlss5/sr/provider_resolution.hpp"
#include "addons/dlss5/sr/xess_dx12.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;
namespace sdk = sr::xess::internal;

struct Context {
  sdk::Configuration config{.output = {1920, 1080}, .quality = 103,
                            .flags = sdk::NDC_VELOCITY | sdk::JITTERED_MOTION
                                     | sdk::INVERTED_DEPTH | sdk::RESPONSIVE_MASK};
  bool supports_nominal = true;
  bool tighter = false;
  int32_t query_error = 0, init_error = 0, destroy_error = 0;
};

Context* next = nullptr;
bool enabled = false;
int32_t native_result = 0;
sr::DispatchResult dispatch_result = sr::DispatchResult::SUCCESS;
sr::FrameDx12 received;
unsigned int queries = 0, native_calls = 0, replaced = 0, failures = 0, bypass = 0, retirements = 0;
unsigned int nominal_queries = 0;
uintptr_t last_retired = 0;
uint32_t native_reset = 0;
const sdk::Execution* original_input = nullptr;
bool unmodified = false;

bool Enabled() noexcept { return enabled; }

sr::DispatchResult Dispatch(const sr::FrameDx12& input) noexcept {
  received = input;
  switch (dispatch_result) {
    case sr::DispatchResult::SUCCESS: ++replaced; break;
    case sr::DispatchResult::FAILED: ++failures; break;
    case sr::DispatchResult::BYPASS: ++bypass; break;
  }
  return dispatch_result;
}

void Retire(sr::Source source, uintptr_t context) noexcept {
  if (source == sr::Source::XESS) {
    ++retirements;
    last_retired = context;
  }
}
}  // namespace

// Exercise the real install path and the public ABI without an Intel runtime.
extern "C" {
__declspec(dllexport) __declspec(noinline) int32_t xessD3D12CreateContext(ID3D12Device* device, Context** context) {
  if (!device || !context || !next) return -1;
  *context = next;
  return 0;
}
__declspec(dllexport) int32_t xessD3D12GetInitParams(void* handle, sdk::Configuration* config) {
  ++queries;
  *config = static_cast<Context*>(handle)->config;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int32_t xessGetOptimalInputResolution(
    void* handle, const sdk::Point* output, uint32_t quality, sdk::Point* best, sdk::Point* minimum, sdk::Point* maximum) {
  ++nominal_queries;
  const auto& context = *static_cast<Context*>(handle);
  if (!context.supports_nominal || quality != context.config.quality
      || context.config.output.x != output->x || context.config.output.y != output->y) return -4;
  *best = quality == 103 ? sdk::Point{1129, 635} : sdk::Point{1280, 720};
  *minimum = quality == 103 ? sdk::Point{960, 540} : *best;
  if (quality == 103 && context.tighter) *minimum = {1024, 576};
  *maximum = {1280, 720};
  return 0;
}
__declspec(dllexport) int32_t xessGetJitterScale(void* handle, float* x, float* y) {
  *x = 0.5f;
  *y = -2.f;
  return static_cast<Context*>(handle)->query_error;
}
__declspec(dllexport) int32_t xessGetVelocityScale(void*, float* x, float* y) {
  *x = 1.25f;
  *y = -2.f;
  return 0;
}
__declspec(dllexport) int32_t xessGetExposureMultiplier(void*, float* multiplier) {
  *multiplier = 0.25f;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int32_t xessD3D12Init(void* handle, const sdk::Configuration* config) {
  auto& context = *static_cast<Context*>(handle);
  if (context.init_error != 0) return context.init_error;
  context.config = *config;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int32_t xessDestroyContext(void* handle) {
  return static_cast<Context*>(handle)->destroy_error;
}
__declspec(dllexport) __declspec(noinline) int32_t xessD3D12Execute(void*, ID3D12GraphicsCommandList*, const sdk::Execution* input) {
  ++native_calls;
  unmodified = input == original_input;
  native_reset = input->reset;
  return native_result;
}
}

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "XeSS test failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

int main() {
  static sr::FrameDx12 upstream;
  static int observations = 0;
  sr::provider_activity::fallback<sr::FrameDx12> = [](const sr::FrameDx12& frame) noexcept {
    upstream = frame;
    ++observations;
  };
  const auto module = GetModuleHandleW(nullptr);
  const auto execute = reinterpret_cast<decltype(&xessD3D12Execute)>(GetProcAddress(module, "xessD3D12Execute"));
  const auto init = reinterpret_cast<decltype(&xessD3D12Init)>(GetProcAddress(module, "xessD3D12Init"));
  const auto destroy = reinterpret_cast<decltype(&xessDestroyContext)>(GetProcAddress(module, "xessDestroyContext"));
  CHECK(execute && init && destroy);
  CHECK(!sr::xess::Install(nullptr, Dispatch, Retire, Enabled));
  CHECK(sr::xess::Install(module, Dispatch, Retire, Enabled));
  CHECK(sr::xess::Install(module, Dispatch, Retire, Enabled));

  const auto create = reinterpret_cast<decltype(&xessD3D12CreateContext)>(GetProcAddress(module, "xessD3D12CreateContext"));
  const auto optimal = reinterpret_cast<decltype(&xessGetOptimalInputResolution)>(
      GetProcAddress(module, "xessGetOptimalInputResolution"));
  CHECK(create && optimal && sr::provider_resolution::Install(module, sr::provider_resolution::Kind::XESS, Enabled));
  Context a, b;
  auto* commands = reinterpret_cast<ID3D12GraphicsCommandList*>(uintptr_t{123});
  const auto texture = [](uintptr_t id) { return reinterpret_cast<ID3D12Resource*>(id); };
  sdk::Execution input{
      .color = texture(1), .motion = texture(2), .depth = texture(3),
      .exposure = texture(4), .mask = texture(5), .output = texture(6),
      .jitter_x = 0.25f, .jitter_y = -0.125f, .exposure_scale = 2.f,
      .render = {960, 540}, .color_base = {1, 2}, .motion_base = {3, 4},
      .depth_base = {5, 6}, .mask_base = {7, 8}, .output_base = {9, 10},
  };
  original_input = &input;
  auto* device = reinterpret_cast<ID3D12Device*>(uintptr_t{101});
  Context* handle = &a;
  const auto owner = [&] { return sr::sizing::Begin(sr::Source::XESS, handle, module); };
  CHECK(create(device, &handle) == -1 && !owner());
  next = &a;
  CHECK(create(device, &handle) == 0 && handle == &a);
  const auto ticket = owner();
  CHECK(ticket);
  enabled = true;
  sr::enabled = true;
  sr::unified_ratio = true;
  sr::global_ratio = 5000;
  sdk::Point best{}, low{}, high{};
  CHECK(optimal(handle, &a.config.output, a.config.quality, &best, &low, &high) == 0);
  CHECK(best.x == input.render.x && best.y == input.render.y && low.x == 960 && high.x == 1280);
  const auto evidence = [&](bool applied) {
    std::lock_guard lock(sr::sizing::state.mutex);
    for (const auto& entry : sr::sizing::state.entries) {
      if (entry.id != ticket || !entry.Live() || entry.api != sr::Api::DX12) continue;
      constexpr auto index = static_cast<size_t>(sr::GameMode::QUALITY);
      const auto& query = entry.modes[index];
      return ((entry.application_queries & (1u << index)) != 0) == applied
          && query.original == sr::RenderExtent{1129, 635}
          && query.returned == (applied ? sr::RenderExtent{960, 540} : query.original)
          && query.minimum.width == (applied ? 960u : 1024u);
    }
    return false;
  };
  CHECK(evidence(true) && init(handle, &a.config) == 0 && owner() == ticket && retirements == 0);
  enabled = false;
  native_result = 2;
  CHECK(execute(&a, commands, &input) == 2 && native_calls == 1 && unmodified && queries == 0 && nominal_queries == 1);
  enabled = true;
  CHECK(execute(&a, commands, &input) == 0 && replaced == 1 && native_calls == 1);
  CHECK(received.size_owner == ticket && evidence(true));
  CHECK(received.source == sr::Source::XESS && received.command_list == commands
        && received.context == reinterpret_cast<uintptr_t>(&a) && received.reset);
  CHECK(received.motion_low_res && received.depth_inverted && received.hdr && received.motion_jittered);
  CHECK(received.render_width == 960 && received.render_height == 540
        && received.output_width == 1920 && received.output_height == 1080);
  // Mode 103 is Quality, despite a 1129-wide recommendation and a 960-wide submission.
  CHECK(received.game_mode == sr::GameMode::QUALITY && received.dynamic_resolution && nominal_queries == 2);
  CHECK(sr::QualityFromDimensions(received.render_width, received.render_height,
                                  received.output_width, received.output_height) == 0);
  CHECK(received.jitter_x == 0.125f && received.jitter_y == 0.25f);
  CHECK(received.mv_scale_x == 600.f && received.mv_scale_y == 540.f);
  CHECK(received.exposure_scale == 0.5f && !received.exposure.resource && !received.auto_exposure);
  const auto read = [](const sr::ResourceDx12& resource, uintptr_t id, uint32_t x, uint32_t y) {
    return resource.resource == reinterpret_cast<ID3D12Resource*>(id)
           && resource.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE && resource.x == x && resource.y == y;
  };
  CHECK(read(received.color, 1, 1, 2) && read(received.motion, 2, 3, 4)
        && read(received.depth, 3, 5, 6) && read(received.bias, 5, 7, 8));
  CHECK(received.output.resource == input.output && received.output.x == 9 && received.output.y == 10
        && received.output.state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  input.render = {1280, 720};
  CHECK(execute(&a, commands, &input) == 0 && !received.reset
        && received.mv_scale_x == 800.f && received.mv_scale_y == 720.f);
  CHECK(received.game_mode == sr::GameMode::QUALITY && received.dynamic_resolution && queries == 1 && nominal_queries == 2);
  CHECK(sr::QualityFromDimensions(received.render_width, received.render_height,
                                  received.output_width, received.output_height) == 2);
  dispatch_result = sr::DispatchResult::FAILED;
  CHECK(execute(&a, commands, &input) == -1000 && failures == 1 && native_calls == 1);
  dispatch_result = sr::DispatchResult::BYPASS;
  native_result = -6;
  CHECK(execute(&a, commands, &input) == -6 && bypass == 1 && native_calls == 2);
  CHECK(observations == 0);
  CHECK(received.reset && native_reset == 1 && !unmodified && input.reset == 0);
  native_result = 0;
  CHECK(execute(&a, commands, &input) == 0 && native_reset == 1 && !unmodified && native_calls == 3);
  CHECK(observations == 1 && upstream.source == sr::Source::XESS && upstream.command_list == commands
        && upstream.context == reinterpret_cast<uintptr_t>(&a) && upstream.output.resource == input.output
        && upstream.output.x == 9 && upstream.output.y == 10 && upstream.output_width == 1920
        && upstream.output_height == 1080 && upstream.render_width == 1280 && upstream.render_height == 720);
  CHECK(retirements == 0 && bypass == 2 && received.context == reinterpret_cast<uintptr_t>(&a));
  a.query_error = -4;
  input.render = {1921, 720};
  CHECK(execute(&a, commands, &input) == 0 && unmodified && !native_reset && native_calls == 4);
  CHECK(observations == 2 && !upstream.render_width && !upstream.render_height);
  input.render = {1280, 720};
  a.query_error = 0;
  a.tighter = true;
  CHECK(retirements == 0 && init(&a, &a.config) == 0);
  CHECK(retirements == 1 && last_retired == reinterpret_cast<uintptr_t>(&a));
  input.mask = nullptr;
  CHECK(execute(&a, commands, &input) == 0 && native_calls == 5 && unmodified);
  input.mask = texture(5);
  b.config.flags = sdk::HIGH_RES_MOTION;
  input.depth = nullptr;
  CHECK(execute(&b, commands, &input) == 0 && native_calls == 6 && unmodified && bypass == 2);
  CHECK(observations == 4 && upstream.context == reinterpret_cast<uintptr_t>(&b));
  input.depth = texture(3);
  dispatch_result = sr::DispatchResult::SUCCESS;
  CHECK(execute(&a, commands, &input) == 0 && received.reset && replaced == 3);
  CHECK(received.size_owner == ticket && evidence(false));
  auto settings = a.config;
  settings.quality = 104;
  settings.flags = sdk::NDC_VELOCITY | sdk::HIGH_RES_MOTION | sdk::LDR_COLOR | sdk::EXPOSURE_TEXTURE;
  a.init_error = -7;
  CHECK(init(&a, &settings) == -7 && retirements == 1);
  CHECK(owner() == ticket && evidence(false));
  CHECK(execute(&a, commands, &input) == 0 && !received.reset && received.hdr);
  CHECK(received.game_mode == sr::GameMode::QUALITY && nominal_queries == 3);
  a.init_error = 0;
  CHECK(init(&a, &settings) == 0 && retirements == 2 && last_retired == reinterpret_cast<uintptr_t>(&a));
  CHECK(execute(&a, commands, &input) == 0 && received.reset && !received.motion_low_res && !received.hdr);
  CHECK(received.game_mode == sr::GameMode::ULTRA_QUALITY && !received.dynamic_resolution && nominal_queries == 4);
  CHECK(received.mv_scale_x == 1200.f && received.mv_scale_y == 1080.f && !received.motion_jittered);
  CHECK(read(received.exposure, 4, 0, 0) && received.exposure_scale == 0.25f && !received.bias.resource);
  b.config.flags = sdk::AUTO_EXPOSURE | sdk::EXPOSURE_TEXTURE;
  b.config.quality = 105;
  b.supports_nominal = false;
  CHECK(execute(&b, commands, &input) == 0 && received.reset && received.auto_exposure && !received.exposure.resource);
  CHECK(received.game_mode == sr::GameMode::ULTRA_QUALITY_PLUS && received.dynamic_resolution && nominal_queries == 5);
  CHECK(received.mv_scale_x == 1.25f && received.mv_scale_y == -2.f && received.exposure_scale == 0.25f);
  sr::xess::Sweep();
  CHECK(execute(&a, commands, &input) == 0 && !received.reset && !received.auto_exposure);
  input.reset = 1;
  CHECK(execute(&a, commands, &input) == 0 && received.reset);
  b.destroy_error = -6;
  CHECK(destroy(&b) == -6 && retirements == 2);
  b.destroy_error = 0;
  CHECK(destroy(&b) == 0 && retirements == 3 && last_retired == reinterpret_cast<uintptr_t>(&b));
  enabled = false;
  input.reset = 0;
  CHECK(execute(&a, commands, &input) == 0 && native_reset && native_calls == 7 && !input.reset);
  CHECK(observations == 5 && upstream.context == reinterpret_cast<uintptr_t>(&a));
  sr::provider_activity::fallback<sr::FrameDx12> = nullptr;
  CHECK(retirements == 4 && last_retired == reinterpret_cast<uintptr_t>(&a));
  CHECK(owner() == ticket);
  CHECK(destroy(&a) == 0 && retirements == 4 && !owner());
  // The same address is recycled more times than the owner table's capacity.
  auto last_ticket = ticket;
  for (size_t index = 0; index <= sr::sizing::state.entries.size(); ++index) {
    CHECK(create(device, &handle) == 0);
    const auto current = owner();
    CHECK(current && current != last_ticket);
    sr::sizing::Complete(last_ticket, {.size_queries = 1, .size_mode = 103});
    {
      std::lock_guard lock(sr::sizing::state.mutex);
      for (const auto& entry : sr::sizing::state.entries) {
        if (entry.id == current) CHECK(!entry.application_queries && !entry.revision);
      }
    }
    CHECK(destroy(handle) == 0 && !owner() && retirements == 4);
    last_ticket = current;
  }
  CHECK(replaced == 8 && failures == 1 && bypass == 2);
  const auto fallback = native_calls;
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto& counters = sdk::hooks.counters;
  CHECK(counters.created == 3 && counters.calls == 16 && counters.attempted == 11);
  CHECK(counters.replaced == replaced && counters.failed == failures && counters.forwarded == fallback);
  CHECK(counters.unknown_context == 1 && counters.invalid_input == 2);
#endif
  CHECK(create(device, &handle) == 0 && owner());
  auto game = a.config;
  game.output = {1920, 1080};
  game.flags = sdk::NDC_VELOCITY | sdk::HIGH_RES_MOTION | (1u << 5);
  input.depth = nullptr;
  input.render = {960, 540};
  a.query_error = 0;
  CHECK(init(&a, &game) == 0);
  const auto before = queries;
  sr::provider_activity::fallback<sr::FrameDx12> = [](const sr::FrameDx12& frame) noexcept { upstream = frame; };
  static sr::provider_activity::OriginalCall12 ticket12;
  static const sr::provider_activity::OriginalReader12 reader12{
      .requested = []() noexcept -> uint64_t { return 45; },
      .observe = [](const sr::FrameDx12& frame, const sr::provider_activity::OriginalCall12& ticket) noexcept {
        ticket12 = ticket;
        sr::provider_activity::Observe(frame);
      }};
  sr::provider_activity::original_reader12 = &reader12;
  CHECK(!enabled && execute(&a, commands, &input) == 0 && unmodified && queries == before + 1);
  CHECK(ticket12.Current() && upstream.motion.resource == input.motion && !upstream.depth.resource && !upstream.reset
        && !upstream.motion_jittered && !upstream.motion_low_res && upstream.motion.x == 3 && upstream.motion.y == 4
        && upstream.mv_scale_x == 1200.f && upstream.mv_scale_y == 1080.f
        && upstream.jitter_x == input.jitter_x * .5f && upstream.jitter_y == input.jitter_y * -2.f);
  game.flags = sdk::JITTERED_MOTION;
  input.depth = texture(3);
  CHECK(init(&a, &game) == 0 && !ticket12.Current());
  CHECK(execute(&a, commands, &input) == 0 && ticket12.Current() && upstream.motion_jittered);
  a.query_error = -2;
  CHECK(execute(&a, commands, &input) == 0 && ticket12.Current() && unmodified);
  CHECK(!upstream.motion.resource && upstream.depth.resource == input.depth && !std::isfinite(upstream.jitter_x));
  a.query_error = 0;
  input.depth = nullptr;
  CHECK(execute(&a, commands, &input) == 0 && ticket12.Current() && unmodified);
  CHECK(upstream.motion.resource == input.motion && !upstream.depth.resource && upstream.motion_low_res);
  native_result = -6;
  CHECK(execute(&a, commands, &input) == -6 && !ticket12.Current());
  native_result = 0;
  sr::provider_activity::original_reader12 = nullptr;
  sr::provider_activity::fallback<sr::FrameDx12> = nullptr;
  CHECK(native_calls == fallback + 5 && retirements == 4);
  sr::provider_resolution::Uninstall();
  sr::xess::Uninstall();
  CHECK(!owner());
  enabled = true;
  CHECK(execute(&a, commands, &input) == 0 && unmodified && native_calls == fallback + 6 && replaced == 8);
  std::printf("SR XeSS PASS replaced=%u fallback=%u failed=%u retired=%u\n", replaced, fallback, failures, retirements);
  return 0;
}
