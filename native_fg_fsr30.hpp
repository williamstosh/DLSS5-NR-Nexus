// SPDX-License-Identifier: MIT
#pragma once

// FSR 3.0 is a coupled upscaler/generator. Its public SDK 1.0.1 dispatch
// has neither a separate Prepare nor the later FSR 3.1 frame id.
namespace native_fg_input::fsr30 {

namespace abi = sr::fsr3::abi;
using Creation = abi::Creation<abi::LegacyInterface>;
using SdkImage = abi::Image;
struct Dispatch {
  void* commands;
  SdkImage color, depth, motion, exposure, reactive, transparency, output;
  float jitter_x, jitter_y, scale_x, scale_y;
  abi::Extent render;
  bool sharpen;
  float sharpness, frame_ms, pre_exposure;
  bool reset;
  float near_z, far_z, fov, meters;
};
struct Configuration {
  void* swapchain;
  void* present;
  void* generate;
  bool enabled, async;
  SdkImage hudless;
  uint32_t flags;
  bool only_generated;
};
static_assert(sizeof(Dispatch) == 1304 && offsetof(Dispatch, reset) == 1280);
static_assert(sizeof(Configuration) == 216 && offsetof(Configuration, hudless) == 32);

// Creation may have cached its backend before our first swapchain. The
// public version callback is the first slot of FfxInterface on all of
// these SDKs. Identify its provider, never call through a game pointer
// or infer DX12 from the game's name, a DLL path or a device address.
inline bool IsDx12Backend(uintptr_t callback) {
  HMODULE module = nullptr;
  return callback
      && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(callback), &module)
      && GetProcAddress(module, "ffxGetInterfaceDX12")
      && GetProcAddress(module, "ffxGetSwapchainDX12")
      && !GetProcAddress(module, "ffxGetInterfaceVK")
      && !GetProcAddress(module, "ffxGetInterfaceDX11");
}

struct Context {
  HMODULE module;
  uint64_t generation;
  uint32_t flags;
  abi::Extent max_render, display;
  uintptr_t chain = 0;
  uint64_t dispatch = 0;
  abi::Extent upscale{};
  std::shared_ptr<sr::provider_activity::OriginalContext12> original12;
  bool native_enabled = false;
  uint64_t native_diagnostic_sequence = 0;
};

inline sr::ModuleHooks<0, 1, std::nullptr_t> layers;
inline sr::ModuleHooks<0, 6, std::nullptr_t> effects;
inline std::unordered_map<uintptr_t, Context> contexts;

template <size_t Index>
int32_t Create(void* context, const Creation* descriptor) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*, const Creation*)>(call.slot.real[0]);
  if (!original) return abi::BACKEND_ERROR;
  const auto result = original(context, descriptor);
  if (result || !call.ready || !context || !descriptor || (descriptor->flags & abi::UPSCALING_ONLY)) return result;
  const bool dx12 = IsDx12Backend(descriptor->shared.callbacks.front());
#if defined(NR_NEXUS_DEV_CONTROL)
  ++legacy_trace.creations;
  legacy_trace.flags = descriptor->flags;
  legacy_trace.dx12 = dx12;
#endif
  if (!dx12) return result;
  fg::input::Expose(Source::FSR_30_FG);
  try {
    RuntimeLock lock(runtime_mutex);
    const auto key = reinterpret_cast<uintptr_t>(context);
    fg::input::route.Forget(Source::FSR_30_FG, key);
    contexts[key] = Context{call.slot.module, call.slot.generation, descriptor->flags,
                            descriptor->max_render, descriptor->display, 0, 0, descriptor->max_upscale,
                            sr::provider_activity::OriginalContext12::Create()};
#if defined(NR_NEXUS_DEV_CONTROL)
    ++legacy_trace.tracked;
#endif
  } catch (...) {
    // Preserve a successful application context even if registration fails.
  }
  return result;
}

inline Image Snapshot(Role role, const SdkImage& surface, abi::Extent extent, ID3D12GraphicsCommandList* list) {
  return ffx::CaptureResource(role, {surface.resource, surface.type, surface.format, surface.width, surface.height,
                                     surface.depth, surface.mips, surface.flags, surface.usage, surface.state},
                              {extent.width, extent.height}, list);
}

template <size_t Index>
int32_t Destroy(void* context) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*)>(call.slot.real[1]);
  if (!original) return abi::BACKEND_ERROR;
  const auto result = original(context);
  if (call.ready && result == 0) {
    RuntimeLock lock(runtime_mutex);
    const auto key = reinterpret_cast<uintptr_t>(context);
    output_framerate::ObserveNativeFsrConfiguration(call.slot.generation, key, 0, false, true, 0);
    fg::input::route.Forget(Source::FSR_30_FG, key);
    contexts.erase(key);
  }
  return result;
}

template <size_t Index>
int32_t Configure(void* context, const Configuration* descriptor) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*, const Configuration*)>(call.slot.real[2]);
  if (!original) return abi::BACKEND_ERROR;
  if (!call.ready || !descriptor) {
    return original(context, descriptor);
  }
  const auto key = reinterpret_cast<uintptr_t>(context);
#if defined(NR_NEXUS_DEV_CONTROL)
  ++legacy_trace.configurations;
  legacy_trace.context = key;
  legacy_trace.requested = descriptor->enabled;
  legacy_trace.enabled = descriptor->enabled;
#endif
  bool registered = false;
  {
    RuntimeLock lock(runtime_mutex);
    const auto it = contexts.find(key);
    registered = it != contexts.end() && it->second.generation == call.slot.generation;
  }
  if (!registered) return original(context, descriptor);
  const auto chain_identity = descriptor->swapchain != nullptr
      ? reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(static_cast<IUnknown*>(descriptor->swapchain))) : 0;
  const auto window = ffx::Window(descriptor->swapchain);
#if defined(NR_NEXUS_DEV_CONTROL)
  legacy_trace.window = window;
#endif
  const auto passive = [&] {
    const auto result = original(context, descriptor);
    if (result == 0) {
      const bool enabled = descriptor->enabled && window != 0;
      {
        RuntimeLock lock(runtime_mutex);
        const auto it = contexts.find(key);
        if (it != contexts.end() && it->second.generation == call.slot.generation) it->second.native_enabled = enabled;
      }
      [[maybe_unused]] auto ticket = output_framerate::ObserveNativeFsrConfiguration(call.slot.generation, key, chain_identity,
          enabled, true, 0);
      if (!ticket && enabled) ticket = output_framerate::ObserveNativeFsrConfiguration(call.slot.generation, key, chain_identity,
          true, true, 0, window, ffx::FsrSwapchainDevice(descriptor->swapchain));
#if defined(NR_NEXUS_DEV_CONTROL)
      namespace trace = temporal_backend::xefg_stage_timing;
      if (trace::Enabled()) TraceLoggingWrite(trace::Provider(), "NativeFsr30PassiveConfigure", TraceLoggingLevel(5),
          TraceLoggingUInt64(call.slot.generation, "Provider"), TraceLoggingUInt64(key, "Context"),
          TraceLoggingUInt64(chain_identity, "Chain"), TraceLoggingUInt64(window, "Window"),
          TraceLoggingPointer(descriptor->present, "PresentCallback"), TraceLoggingPointer(descriptor->generate, "GenerateCallback"),
          TraceLoggingBool(descriptor->enabled, "Enabled"), TraceLoggingUInt64(ticket, "OutputEpoch"));
#endif
    }
    return result;
  };
  if (!window) {
    fg::input::route.Forget(Source::FSR_30_FG, key);
    return passive();
  }
  if (fg::input::route.Selected() != Source::FSR_30_FG) return passive();
  const bool automatic = fg::input::route.Automatic();
  const auto ticket = fg::input::route.Begin(Source::FSR_30_FG, key, window, automatic ? chain_identity : 0);
  if (!ticket) return passive();
  auto request = *descriptor;
  request.enabled = false;
  request.only_generated = false;
  const auto result = original(context, &request);
  if (result == 0) output_framerate::ObserveNativeFsrConfiguration(call.slot.generation, key, 0, false, true, 0);
#if defined(NR_NEXUS_DEV_CONTROL)
  legacy_trace.enabled = request.enabled;
  legacy_trace.result = result;
#endif
  fg::input::route.Complete(ticket, descriptor->enabled, result == 0);
  if (automatic && result != 0) return passive();
  if (ticket != fg::input::route.Current()) return result;
  RuntimeLock lock(runtime_mutex);
  const auto it = contexts.find(key);
  if (it == contexts.end() || it->second.generation != call.slot.generation) return result;
  it->second.chain = reinterpret_cast<uintptr_t>(request.swapchain);
  if (result == 0) it->second.native_enabled = false;
  if (request.hudless.resource) {
    batch.For(ticket, std::nullopt).hudless = Snapshot(Role::HUDLESS, request.hudless, it->second.display, nullptr);
  }
  return result;
}

inline void ObserveAcceptedUpscale(void* context, const Dispatch* request, uint64_t generation, int32_t result) noexcept {
  namespace lv = ui::layer_view;
  if (result || !request || !lv::ObserveWanted(lv::Reader::FG) || HoldingRuntimeLock()) return;
  try {
    Context entry;
    uint64_t sequence = 0;
    {
      RuntimeLock lock(runtime_mutex);
      const auto found = contexts.find(reinterpret_cast<uintptr_t>(context));
      if (found == contexts.end() || found->second.generation != generation || !found->second.native_enabled) return;
      entry = found->second;
      // FSR 3.0 couples the FG prepare to the upscaler's accepted dispatch.
      // Its native enabled state distinguishes this from ordinary FSR SR.
      sequence = ++found->second.native_diagnostic_sequence;
    }
    const auto image = [](const SdkImage& input) {
      return ffx::Resource{input.resource, input.type, input.format, input.width, input.height,
                           input.depth, input.mips, input.flags, input.usage, input.state};
    };
    ffx::ObserveAcceptedGuides(reinterpret_cast<uintptr_t>(context), generation, sequence, request->commands,
        {request->render.width, request->render.height}, {entry.display.width, entry.display.height}, entry.flags,
        image(request->motion), image(request->depth), request->scale_x, request->scale_y,
        request->jitter_x, request->jitter_y, request->reset);
  } catch (...) {}
}

// The 1.0.1 coupled SDK uses FFX resource states. Its creation descriptor
// gives the upscale size separately from the interpolated display size.
inline int32_t ForwardUpscale(void* context, const Dispatch* request, uint64_t generation,
                              int32_t (*original)(void*, const Dispatch*)) {
  namespace api = sr::ffx::internal;
  namespace activity = sr::provider_activity;
  const auto forward = [&] {
    const auto result = original(context, request);
    ObserveAcceptedUpscale(context, request, generation, result);
    return result;
  };
  const auto* reader = activity::original_reader12.load(std::memory_order_acquire);
  if (!reader || sr::ProviderCallScope::inside || HoldingRuntimeLock() || !reader->requested()) {
    return forward();
  }
  const auto key = reinterpret_cast<uintptr_t>(context);
  activity::OriginalCall12 receipt;
  api::Context shape{};
  {
    RuntimeLock lock(runtime_mutex);
    const auto it = contexts.find(key);
    if (it != contexts.end() && it->second.generation == generation
        && !(it->second.flags & (abi::UPSCALING_ONLY | abi::INTERPOLATION_ONLY))) {
      const auto& entry = it->second;
      receipt = activity::BeginOriginal12(entry.original12);
      shape.lifetime = key;
      shape.flags = entry.flags;
      shape.max_render = {entry.max_render.width, entry.max_render.height};
      shape.max_output = {entry.upscale.width, entry.upscale.height};
    }
  }
  if (!receipt.configuration) return forward();
  const sr::ProviderCallScope scope;
  const auto result = forward();
  if (result || !receipt.Current()) return result;
  static_assert(offsetof(Dispatch, output) == offsetof(game_inputs::abi::fsr3::DispatchUpscaleDescription, upscaleOutput));
  static_assert(offsetof(Dispatch, reset) == offsetof(game_inputs::abi::fsr3::DispatchUpscaleDescription, reset));
  const auto image = [](const SdkImage& input) {
    return api::Resource{input.resource, input.type, input.format, input.width, input.height,
                         input.depth, input.mips, input.flags, input.usage, input.state};
  };
  const api::DispatchInfo fields{
      .commands = request->commands,
      .color = image(request->color), .depth = image(request->depth),
      .motion = image(request->motion), .output = image(request->output),
      .jitter = {request->jitter_x, request->jitter_y}, .motion_scale = {request->scale_x, request->scale_y},
      .render = {request->render.width, request->render.height},
      .time_ms = request->frame_ms, .pre_exposure = request->pre_exposure, .reset = request->reset};
  sr::FrameDx12 frame;
  if (!api::Describe(shape, fields, &frame, true)) return result;
  api::ValidateOriginalGuides(fields, &frame);
  ComPtr<ID3D12GraphicsCommandList> list;
  list.Attach(NativeStreamlineCommandList(reinterpret_cast<sl::CommandBuffer*>(request->commands)));
  if (!list) return result;
  frame.command_list = list.Get();
  frame.reset = request->reset;
  activity::ObserveOriginal12(frame, receipt);
  return result;
}

// Unlike FSR 3.1, motion and depth are supplied to the upscaler even
// when presentation interpolation is disabled. Copy while still valid
// and publish the dispatch only if the game's upscaler actually ran.
template <size_t Index>
int32_t Upscale(void* context, const Dispatch* request) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*, const Dispatch*)>(call.slot.real[3]);
  if (!original) return abi::BACKEND_ERROR;
  const auto ticket = fg::input::route.Current();
#if defined(NR_NEXUS_DEV_CONTROL)
  ++legacy_trace.dispatches;
#endif
  if (!call.ready || !request || !context) return original(context, request);
  if (!ticket) return ForwardUpscale(context, request, call.slot.generation, original);
  if (ticket.source != Source::FSR_30_FG || ticket.context != reinterpret_cast<uintptr_t>(context)) {
    const auto result = original(context, request);
    ObserveAcceptedUpscale(context, request, call.slot.generation, result);
    return result;
  }
  ComPtr<ID3D12GraphicsCommandList> list;
  list.Attach(NativeStreamlineCommandList(reinterpret_cast<sl::CommandBuffer*>(request->commands)));
  Frame frame;
  if (list) {
    RuntimeLock lock(runtime_mutex);
    auto it = contexts.find(ticket.context);
    const auto render = request->render;
    if (it != contexts.end() && it->second.generation == call.slot.generation && render.width && render.height
        && render.width <= it->second.max_render.width && render.height <= it->second.max_render.height) {
      auto& entry = it->second;
      const auto grid = entry.flags & abi::DISPLAY_MOTION ? entry.display : render;
      frame.token = ++entry.dispatch;
      frame.motion = Snapshot(Role::MOTION, request->motion, grid, list.Get());
      frame.depth = Snapshot(Role::DEPTH, request->depth, render, list.Get());
      frame.parameters = Parameters{.scale_x = request->scale_x / grid.width, .scale_y = request->scale_y / grid.height,
          .jitter_x = request->jitter_x, .jitter_y = request->jitter_y,
          .inverted = (entry.flags & abi::INVERTED_DEPTH) != 0,
          .jittered = (entry.flags & abi::JITTERED_MOTION) != 0, .reset = request->reset};
    }
  }
  const auto result = original(context, request);
  if (frame.token && !result) {
    RuntimeLock lock(runtime_mutex);
    if (ticket == fg::input::route.Current()) {
#if defined(NR_NEXUS_DEV_CONTROL)
      ++legacy_trace.accepted;
      legacy_trace.motion = frame.motion.identity;
      legacy_trace.depth = frame.depth.identity;
#endif
      frame.prepared = true;
      batch.For(ticket, frame.token) = std::move(frame);
    }
  }
  return result;
}

template <size_t Index>
int32_t RegisterUi(void* chain, SdkImage image) {
  const auto call = layers.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*, SdkImage)>(call.slot.real[0]);
  if (!original) return abi::BACKEND_ERROR;
  const auto result = original(chain, image);
  const auto ticket = fg::input::route.Current();
  if (!result && call.ready && ticket.source == Source::FSR_30_FG) {
    RuntimeLock lock(runtime_mutex);
    auto it = contexts.find(ticket.context);
    if (it != contexts.end() && chain && it->second.chain == reinterpret_cast<uintptr_t>(chain)) {
      batch.For(ticket, std::nullopt).ui = Snapshot(Role::UI, image, it->second.display, nullptr);
    }
  }
  return result;
}

template <size_t Index>
int32_t Skip(void* context) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*)>(call.slot.real[4]);
  if (!original) return abi::BACKEND_ERROR;
  const auto result = original(context);
  if (!result && call.ready) {
    output_framerate::InvalidateNativeFsrGenerate(call.slot.generation, reinterpret_cast<uintptr_t>(context), true);
  }
  if (!result && call.ready && fg::input::route.Selected() == Source::FSR_30_FG) {
    RuntimeLock lock(runtime_mutex);
    if (batch.lease.source == Source::FSR_30_FG && batch.lease.context == reinterpret_cast<uintptr_t>(context)) {
      batch.frames.clear();
    }
  }
  return result;
}

// FSR 3.0.3 public ffx_types.h: no context or frameID in Generate.
struct LegacyGenerate {
  void* commands;
  SdkImage color, outputs[4];
  uint32_t generated;
  bool reset;
  uint32_t transfer;
  float luminance[2];
};

static_assert(offsetof(LegacyGenerate, generated) == 888 && offsetof(LegacyGenerate, reset) == 892);

template <size_t Index>
int32_t Generate(const LegacyGenerate* request) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(const LegacyGenerate*)>(call.slot.real[5]);
  if (!original) return abi::BACKEND_ERROR;
  const auto ticket = call.ready && request ? output_framerate::BeginNativeFsrGenerate(call.slot.generation, 0, true,
      reinterpret_cast<uintptr_t>(request->color.resource), 0) : 0;
  const auto result = original(request);
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (call.ready && request && trace::Enabled()) TraceLoggingWrite(trace::Provider(), "NativeFsr30PassiveGenerate", TraceLoggingLevel(5),
      TraceLoggingUInt64(call.slot.generation, "Provider"), TraceLoggingUInt64(ticket, "OutputEpoch"),
      TraceLoggingPointer(request->commands, "Commands"), TraceLoggingPointer(request->color.resource, "Source"),
      TraceLoggingPointer(request->outputs[0].resource, "Output"), TraceLoggingUInt32(request->generated, "Generated"),
      TraceLoggingBool(request->reset, "Reset"), TraceLoggingInt32(result, "Result"));
#endif
  if (ticket == 0) return result;
  uint32_t generated = result == 0 && request->commands && !request->reset && request->generated <= 4 ? request->generated : 0;
  for (uint32_t i = 0; i < generated; ++i) {
    if (!request->outputs[i].resource || request->outputs[i].resource == request->color.resource) {
      generated = 0;
      break;
    }
  }
  auto recording = generated != 0 ? submission::ObservePassiveNativeForward(
      static_cast<ID3D12CommandList*>(request->commands)) : nullptr;
  output_framerate::ObserveNativeFsrGenerate(ticket, generated, SteadyNowNs(), std::move(recording));
  return result;
}

inline void Install(HMODULE module) {
  constexpr auto enabled = +[]() noexcept { return true; };
  if (fg::input::route.Selected() == Source::FSR_30_FG && GetProcAddress(module, "ffxGetInterfaceDX12")) {
    layers.Install(module, nullptr, nullptr, enabled, {"ffxRegisterFrameinterpolationUiResourceDX12"}, {},
        []<size_t I>() { return std::array{reinterpret_cast<void*>(&RegisterUi<I>)}; });
  }
  if (!GetProcAddress(module, "ffxFsr3DispatchFrameGeneration")
      || GetProcAddress(module, "ffxFsr3ContextDispatchFrameGenerationPrepare")
      || GetProcAddress(module, "ffxFsr3GetEffectVersion")) return;
  effects.Install(module, nullptr, nullptr, enabled,
      {"ffxFsr3ContextCreate", "ffxFsr3ContextDestroy", "ffxFsr3ConfigureFrameGeneration",
       "ffxFsr3ContextDispatchUpscale", "ffxFsr3SkipPresent", "ffxFsr3DispatchFrameGeneration"}, {},
      []<size_t I>() {
        return std::array{reinterpret_cast<void*>(&Create<I>), reinterpret_cast<void*>(&Destroy<I>),
            reinterpret_cast<void*>(&Configure<I>), reinterpret_cast<void*>(&Upscale<I>), reinterpret_cast<void*>(&Skip<I>),
            reinterpret_cast<void*>(&Generate<I>)};
      });
}

inline void Sweep() {
  layers.Sweep();
  effects.Sweep();
  // A ReShade device callback may hold its device lock while another thread
  // holds runtime_mutex inside NGX. Stale contexts can wait for the next scan.
  RuntimeTryLock lock(runtime_mutex);
  if (!lock.owns_lock()) return;
  std::erase_if(contexts, [](const auto& pair) {
    if (effects.Find(pair.second.module, pair.second.generation).module) return false;
    output_framerate::ObserveNativeFsrConfiguration(pair.second.generation, pair.first, 0, false, true, 0);
    fg::input::route.Forget(Source::FSR_30_FG, pair.first);
    return true;
  });
}

inline void Uninstall() {
  layers.Uninstall();
  effects.Uninstall();
}

}  // namespace native_fg_input::fsr30
