// SPDX-License-Identifier: MIT
#pragma once

// Included inside dlss5::internal, next to the input batch. The FFX loader
// shares Create, Dispatch and Destroy with SR; it must only be hooked once.
namespace native_fg_input::ffx {

namespace api = sr::ffx::internal;
namespace sdk = temporal_backend::opti_ffx::internal;
using api::Dimensions;
using api::Header;
using api::Resource;

struct Creation {
  Header header;
  uint32_t flags;
  Dimensions display, max_render;
  uint32_t format;
};
struct Chain {
  Header header;
  IDXGISwapChain4** swapchain;
};
struct Layer {
  Header header;
  Resource resource;
  uint32_t flags;
};
// The v1 and v2 prefixes through motion are identical; v1 has no defined reset.
struct Prepare {
  Header header;
  uint64_t id;
  uint32_t flags;
  void* commands;
  Dimensions render;
  api::Coordinates jitter, scale;
  float time;
  bool reset;
  float near_plane, far_plane, vertical_fov, meters;
  Resource depth, motion;
};
static_assert(offsetof(Prepare, depth) == 88 && offsetof(Prepare, motion) == 136);
static_assert(sizeof(Resource) == sizeof(sdk::ConfigureEffect::Resource));
inline constexpr uint64_t WRAP_CHAIN = 0x30001, NEW_CHAIN = 0x30005, HWND_CHAIN = 0x30006, REGISTER_UI = 0x30002;

struct Context {
  HMODULE module = nullptr;
  uint64_t generation = 0;
  uint32_t flags = 0;
  Dimensions display{}, max_render{};
  uintptr_t chain = 0;
};
inline std::unordered_map<uintptr_t, Context> contexts;
inline sr::ModuleHooks<0, 1, std::nullptr_t> configuration;

inline uintptr_t FsrSwapchainDevice(void* chain) {
  ComPtr<ID3D12Device> device;
  return chain != nullptr && SUCCEEDED(static_cast<IDXGISwapChain*>(chain)->GetDevice(IID_PPV_ARGS(&device)))
      ? reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(device.Get())) : 0;
}

inline uintptr_t Window(void* chain) {
  DXGI_SWAP_CHAIN_DESC desc{};
  return chain && SUCCEEDED(static_cast<IDXGISwapChain*>(chain)->GetDesc(&desc))
      ? reinterpret_cast<uintptr_t>(desc.OutputWindow) : 0;
}

inline void Created(HMODULE module, uint64_t generation, void* context, const Header* description) {
  Context entry{.module = module, .generation = generation};
  if (description->type == sdk::CREATE_EFFECT) {
    // Never interpret a Vulkan device/command buffer as COM.
    const auto* backend = description->next;
    for (size_t i = 0; backend && backend->type != api::BACKEND_DX12 && i < 32; ++i) backend = backend->next;
    if (!backend || backend->type != api::BACKEND_DX12) return;
    Creation request;
    std::memcpy(&request, description, sizeof(request));
    entry.flags = request.flags;
    entry.display = request.display;
    entry.max_render = request.max_render;
    if (!entry.display.width || !entry.display.height || !GetProcAddress(module, "ffxConfigure")) return;
    fg::input::Expose(Source::FSR_FG);
  } else if (description->type == WRAP_CHAIN || description->type == NEW_CHAIN || description->type == HWND_CHAIN) {
    Chain request;
    std::memcpy(&request, description, sizeof(request));
    if (!request.swapchain || !*request.swapchain) return;
    entry.chain = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(*request.swapchain));
  } else {
    return;
  }
  RuntimeLock lock(runtime_mutex);
  contexts.insert_or_assign(reinterpret_cast<uintptr_t>(context), entry);
}

inline void Destroyed(uint64_t generation, void* context) {
  const auto key = reinterpret_cast<uintptr_t>(context);
  RuntimeLock lock(runtime_mutex);
  auto it = contexts.find(key);
  if (it == contexts.end() || it->second.generation != generation) return;
  output_framerate::ObserveNativeFsrConfiguration(generation, key, 0, false, false, 0);
  fg::input::route.Forget(Source::FSR_FG, key);
  contexts.erase(it);
}

inline bool BindActualResource(const Resource& resource, Dimensions region, sr::ResourceDx12* bound) {
  // Game backends can start with FFX COMMON and OR in their read bits.
  // COMMON contributes zero in D3D12, unlike the API's explicit bit 0.
  auto binding = resource;
  if (binding.state == 5 || binding.state == 9 || binding.state == 13) binding.state &= ~1u;
  return api::Bind(binding, region, bound);
}

inline Image CaptureResource(Role role, const Resource& resource, Dimensions region, ID3D12GraphicsCommandList* list) {
  sr::ResourceDx12 bound;
  if (!BindActualResource(resource, region, &bound)) return {};
  return Capture(role, bound.resource, bound.state, 0, 0, region.width, region.height, !list, list);
}

// MFG Unlocker game_inputs::FindFfx, restricted to Prepare's optional camera.
// The SDK owns the chain. Copy only the extension, never retain a pointer to it.
inline bool ReadPrepareCamera(const Header* chain, ::game_inputs::abi::ffx::DispatchFrameGenerationPrepareCamera& info) noexcept {
  __try {
    for (int i = 0; chain && i < 16; ++i, chain = chain->next) {
      if (chain->type == ::game_inputs::abi::ffx::kDispatchFrameGenerationPrepareCamera) {
        std::memcpy(&info, chain, sizeof(info));
        return true;
      }
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
  return false;
}

inline void BindPrepareCamera(const Prepare& request, uint32_t flags, Parameters& params) noexcept {
  ::game_inputs::abi::ffx::DispatchFrameGenerationPrepareCamera info;
  if (!ReadPrepareCamera(request.header.next, info)) return;
  ::game_inputs::Camera camera;
  const float aspect = static_cast<float>(request.render.width) / request.render.height;
  if (!::game_inputs::CameraFromAxes(info.cameraPosition, info.cameraUp, info.cameraRight, info.cameraForward,
          request.vertical_fov, aspect, request.near_plane, request.far_plane, params.inverted,
          (flags & ::game_inputs::abi::ffx::kDepthInfinite) != 0, camera)) return;
  auto& current = params.camera.emplace(StreamlineCameraConstants{.jitter_x = params.jitter_x, .jitter_y = params.jitter_y,
      .depth_inverted = params.inverted, .motion_jittered = params.jittered, .reset = params.reset});
  for (size_t i = 0; i < current.view.size(); ++i) {
    current.view[i] = static_cast<float>(camera.view[i]);
    current.projection[i] = static_cast<float>(camera.projection[i]);
  }
}

// Observe the actual native FG prepare, independently of the source
// selection used when Nexus owns presentation. The callback runs only after
// the original FFX call succeeds; a Nexus-consumed (not forwarded) prepare
// is instead observed at the real Nexus FG consumer.
inline void ObserveAcceptedGuides(uintptr_t owner, uint64_t generation, uint64_t sequence,
    void* commands, Dimensions render, Dimensions display, uint32_t flags,
    const Resource& motion, const Resource& depth, float sx, float sy, float jx, float jy, bool reset,
    const Parameters* calibration = nullptr) noexcept {
  namespace lv = ui::layer_view;
  if (!lv::ObserveWanted(lv::Reader::FG) || !commands) return;
  try {
    ComPtr<ID3D12GraphicsCommandList> list;
    list.Attach(NativeStreamlineCommandList(reinterpret_cast<sl::CommandBuffer*>(commands)));
    if (!list) return;
    ComPtr<ID3D12Device> device;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return;
    const auto grid = flags & api::DISPLAY_MOTION ? display : render;
    sr::ResourceDx12 m{}, d{};
    const bool have_m = BindActualResource(motion, grid, &m);
    const bool have_d = BindActualResource(depth, render, &d);
    const auto mv = lv::Dx12Plane(have_m ? m.resource : nullptr, 0, 0, grid.width, grid.height, lv::Origin::GAME);
    const auto dv = lv::Dx12Plane(have_d ? d.resource : nullptr, 0, 0, render.width, render.height, lv::Origin::GAME);
    lv::Details details{.api = lv::Api::DX12, .consumer = lv::Reader::FG,
        .device = reinterpret_cast<uintptr_t>(device.Get()), .context = owner, .epoch = generation, .sequence = sequence,
        .motion = mv, .depth = dv, .motion_scale_x = sx, .motion_scale_y = sy,
        .jitter_x = jx, .jitter_y = jy, .jitter_known = true, .reset = reset,
        .depth_direction_known = true, .depth_near_one = (flags & api::INVERTED_DEPTH) != 0,
        .render_width = render.width, .render_height = render.height, .output_width = display.width, .output_height = display.height};
    if (calibration && calibration->camera) {
      details.camera_known = true;
      std::ranges::copy(calibration->camera->projection, details.camera.begin());
    }
    lv::Inputs view{.depth = dv.region, .motion = mv.region,
        .motion_to_uv_x = grid.width ? sx / grid.width : 0.f, .motion_to_uv_y = grid.height ? sy / grid.height : 0.f,
        .depth_direction_known = true, .depth_near_one = details.depth_near_one};
    // The native prepare API has no current scene color. Do not mix a
    // later Generate/backbuffer with the present motion history.
    const auto actual = lv::NativeBindingsDx12{.depth = lv::Dx12Read(dv, true), .motion = lv::Dx12Read(mv)};
    if (!lv::Wanted(lv::Reader::FG)) {
      lv::PublishDetails(details);
      return;
    }
    ComputeStateEnvelope state(list.Get());
    state.StopCapture();
    const bool restore = state.CanInject();
    if (restore) state.MarkInjectionCommandsRecorded();
    const InjectedCommandScope injected;
    lv::ObserveBorrowedDx12(list.Get(), details, view, actual, {d.state, m.state, D3D12_RESOURCE_STATE_COMMON}, restore);
  } catch (...) {}
}

inline void ForwardedPrepare(uint64_t generation, void* context, const Header* description, uint32_t result) noexcept {
  namespace lv = ui::layer_view;
  if (result || !description || !lv::ObserveWanted(lv::Reader::FG)
      || (description->type != sdk::DISPATCH_PREPARE && description->type != sdk::DISPATCH_PREPARE_V2)) return;
  try {
    Context entry;
    {
      RuntimeLock lock(runtime_mutex);
      const auto found = contexts.find(reinterpret_cast<uintptr_t>(context));
      if (found == contexts.end() || found->second.generation != generation || !found->second.display.width) return;
      entry = found->second;
    }
    Prepare request;
    std::memcpy(&request, description, sizeof(request));
    Parameters calibration{.scale_x = request.scale.x, .scale_y = request.scale.y,
        .jitter_x = request.jitter.x, .jitter_y = request.jitter.y, .inverted = (entry.flags & api::INVERTED_DEPTH) != 0,
        .reset = description->type == sdk::DISPATCH_PREPARE_V2 && request.reset};
    if (request.header.next && request.render.width && request.render.height) BindPrepareCamera(request, entry.flags, calibration);
    ObserveAcceptedGuides(reinterpret_cast<uintptr_t>(context), generation, request.id, request.commands,
        request.render, entry.display, entry.flags, request.motion, request.depth,
        request.scale.x, request.scale.y, request.jitter.x, request.jitter.y, calibration.reset, &calibration);
  } catch (...) {}
}

// Prepare is the last use guaranteed by the game for motion and depth. Take
// a snapshot on that list, ordered to the presentation queue at submission.
inline bool Consume(uint64_t generation, void* context, const Header* description) {
  if (description->type != sdk::DISPATCH_PREPARE && description->type != sdk::DISPATCH_PREPARE_V2) return false;
  const auto owner = fg::input::route.Current();
  if (fg::input::route.Selected() != Source::FSR_FG) return false;
  Prepare request;
  std::memcpy(&request, description, sizeof(request));
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgFfxPrepare", TraceLoggingLevel(5),
        TraceLoggingUInt64(generation, "ApiGeneration"), TraceLoggingPointer(context, "Context"),
        TraceLoggingUInt64(owner.context, "ActiveContext"), TraceLoggingUInt64(owner.generation, "Generation"),
        TraceLoggingUInt64(description->type, "Type"), TraceLoggingUInt64(request.id, "FrameToken"),
        TraceLoggingPointer(request.commands, "Commands"), TraceLoggingUInt32(request.render.width, "RenderWidth"),
        TraceLoggingUInt32(request.render.height, "RenderHeight"),
        TraceLoggingPointer(request.motion.image, "Motion"), TraceLoggingUInt32(request.motion.state, "MotionState"),
        TraceLoggingUInt32(request.motion.type, "MotionType"), TraceLoggingUInt32(request.motion.width, "MotionWidth"),
        TraceLoggingPointer(request.depth.image, "Depth"), TraceLoggingUInt32(request.depth.state, "DepthState"),
        TraceLoggingUInt32(request.depth.type, "DepthType"), TraceLoggingUInt32(request.depth.width, "DepthWidth"));
  }
#endif
  if (owner.source != Source::FSR_FG || owner.context != reinterpret_cast<uintptr_t>(context)) return false;
  ComPtr<ID3D12GraphicsCommandList> list;
  list.Attach(NativeStreamlineCommandList(reinterpret_cast<sl::CommandBuffer*>(request.commands)));
  // These snapshots track the recording and its queue fence directly.
  // They don't need the Present color write watch (which requires a single
  // vtable across every command list in the process).
  const bool tracked = list && (list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT
                                || list->GetType() == D3D12_COMMAND_LIST_TYPE_COMPUTE);
  RuntimeLock lock(runtime_mutex);
  auto it = contexts.find(owner.context);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgFfxState", TraceLoggingLevel(5),
        TraceLoggingUInt64(request.id, "FrameToken"), TraceLoggingPointer(list.Get(), "List"),
        TraceLoggingUInt32(tracked, "Tracked"),
        TraceLoggingUInt64(it != contexts.end() ? it->second.generation : 0, "ApiGeneration"),
        TraceLoggingUInt32(it != contexts.end() ? it->second.max_render.width : 0, "MaxWidth"),
        TraceLoggingUInt32(it != contexts.end() ? it->second.max_render.height : 0, "MaxHeight"));
  }
#endif
  if (!tracked) return false;
  if (it == contexts.end() || it->second.generation != generation || owner != fg::input::route.Current()) return false;
  const auto& entry = it->second;
  const auto render = request.render;
  if (!render.width || !render.height || render.width > entry.max_render.width || render.height > entry.max_render.height) {
    return false;
  }
  const auto grid = entry.flags & api::DISPLAY_MOTION ? entry.display : render;
  auto& frame = batch.For(owner, request.id);
  frame.motion = CaptureResource(Role::MOTION, request.motion, grid, list.Get());
  frame.depth = CaptureResource(Role::DEPTH, request.depth, render, list.Get());
  frame.parameters = Parameters{.scale_x = request.scale.x / grid.width, .scale_y = request.scale.y / grid.height,
      .jitter_x = request.jitter.x, .jitter_y = request.jitter.y, .inverted = (entry.flags & api::INVERTED_DEPTH) != 0,
      .jittered = (entry.flags & api::JITTERED_MOTION) != 0,
      .reset = description->type == sdk::DISPATCH_PREPARE_V2 && request.reset};
  if (request.header.next) BindPrepareCamera(request, entry.flags, *frame.parameters);
  frame.prepared = true;
  // Configure already assigned this Prepare to the current frontend.
  // A missing tag changes the available fields, not the protocol owner.
  return true;
}

inline uint32_t Configure(HMODULE module, api::DispatchApiFn original, void** context, const Header* description) {
  const auto key = reinterpret_cast<uintptr_t>(*context);
  if (description->type == REGISTER_UI) {
    const auto result = original(context, description);
    const auto owner = fg::input::route.Current();
    if (result != 0 || owner.source != Source::FSR_FG) return result;
    RuntimeLock lock(runtime_mutex);
    auto chain = contexts.find(key);
    auto effect = contexts.find(owner.context);
    if (chain != contexts.end() && effect != contexts.end() && chain->second.module == module
        && chain->second.chain && chain->second.chain == effect->second.chain) {
      Layer layer;
      std::memcpy(&layer, description, sizeof(layer));
      batch.For(owner, std::nullopt).ui = CaptureResource(Role::UI, layer.resource, effect->second.display, nullptr);
    }
    return result;
  }
  if (description->type != sdk::CONFIGURE_EFFECT) return original(context, description);
  Context entry;
  {
    RuntimeLock lock(runtime_mutex);
    auto it = contexts.find(key);
    if (it != contexts.end()) entry = it->second;
  }
  if (entry.module != module || !entry.display.width) return original(context, description);
  sdk::ConfigureEffect request;
  std::memcpy(&request, description, sizeof(request));
  const auto chain_identity = request.swapchain != nullptr ? reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(static_cast<IUnknown*>(request.swapchain))) : 0;
  const auto window = Window(request.swapchain);
  // A manual generator owns its output textures; disabling a swapchain
  // callback would not revoke the caller's own DispatchGenerate.
  const auto passive = [&] {
    const auto result = original(context, description);
    if (result == 0 && key == reinterpret_cast<uintptr_t>(*context)) {
      const bool enabled = request.enabled && window != 0 && (request.flags & sdk::NO_SWAPCHAIN_CONTEXT_NOTIFY) == 0;
      [[maybe_unused]] auto ticket = output_framerate::ObserveNativeFsrConfiguration(entry.generation, key, chain_identity,
          enabled, false, request.frame_id);
      if (!ticket && enabled) ticket = output_framerate::ObserveNativeFsrConfiguration(entry.generation, key, chain_identity,
          true, false, request.frame_id, window, FsrSwapchainDevice(request.swapchain));
#if defined(NR_NEXUS_DEV_CONTROL)
      namespace trace = temporal_backend::xefg_stage_timing;
      if (trace::Enabled()) TraceLoggingWrite(trace::Provider(), "NativeFsr31PassiveConfigure", TraceLoggingLevel(5),
          TraceLoggingUInt64(entry.generation, "Provider"), TraceLoggingUInt64(key, "Context"),
          TraceLoggingUInt64(chain_identity, "Chain"), TraceLoggingUInt64(window, "Window"),
          TraceLoggingUInt64(request.frame_id, "Frame"), TraceLoggingBool(request.enabled, "Enabled"),
          TraceLoggingUInt64(ticket, "OutputEpoch"));
#endif
    }
    return result;
  };
  if (!window || (request.flags & sdk::NO_SWAPCHAIN_CONTEXT_NOTIFY) != 0) {
    fg::input::route.Forget(Source::FSR_FG, key);
    return passive();
  }
  if (fg::input::route.Selected() != Source::FSR_FG) return passive();
  const bool automatic = fg::input::route.Automatic();
  const auto ticket = fg::input::route.Begin(Source::FSR_FG, key, window, automatic ? chain_identity : 0);
  if (!ticket) return passive();
  auto forwarded = request;
  forwarded.enabled = false;
  forwarded.only_generated = false;
  const auto result = original(context, reinterpret_cast<const Header*>(&forwarded));
  if (result == 0) output_framerate::ObserveNativeFsrConfiguration(entry.generation, key, 0, false, false, request.frame_id);
  fg::input::route.Complete(ticket, request.enabled, result == 0 && key == reinterpret_cast<uintptr_t>(*context));
  if (automatic && result != 0) return passive();
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgFfxConfigure", TraceLoggingLevel(5),
        TraceLoggingUInt64(entry.generation, "ApiGeneration"), TraceLoggingUInt64(key, "Context"),
        TraceLoggingUInt64(ticket.generation, "Generation"), TraceLoggingUInt64(request.frame_id, "FrameToken"),
        TraceLoggingUInt32(request.enabled, "Requested"), TraceLoggingUInt32(forwarded.enabled, "Forwarded"),
        TraceLoggingUInt32(result, "Result"), TraceLoggingUInt32(entry.flags, "Flags"),
        TraceLoggingUInt32(entry.display.width, "Width"), TraceLoggingUInt32(entry.display.height, "Height"),
        TraceLoggingPointer(request.hudless.resource, "Hudless"),
        TraceLoggingUInt32(request.hudless.description[0], "HudlessType"),
        TraceLoggingUInt32(request.hudless.description[2], "HudlessWidth"),
        TraceLoggingUInt32(request.hudless.state, "HudlessState"));
  }
#endif
  if (ticket != fg::input::route.Current()) return result;
  const auto chain = reinterpret_cast<uintptr_t>(
      renodx::utils::directx::NativeIdentity(static_cast<IUnknown*>(request.swapchain)));
  RuntimeLock lock(runtime_mutex);
  auto it = contexts.find(key);
  if (it == contexts.end() || it->second.generation != entry.generation) return result;
  it->second.chain = chain;
  Resource hudless;
  std::memcpy(&hudless, &request.hudless, sizeof(hudless));
  if (hudless.image) batch.For(ticket, request.frame_id).hudless =
      CaptureResource(Role::HUDLESS, hudless, entry.display, nullptr);
  return result;
}

template <size_t Index>
uint32_t ConfigureEntry(void** context, const Header* description) {
  const auto call = configuration.slots[Index].Enter();
  const auto original = reinterpret_cast<api::DispatchApiFn>(call.slot.real[0]);
  if (!original) return api::RUNTIME_ERROR;
  const sr::ProviderCallScope scope;
  if (scope.nested || !call.ready || !context || !*context || !description) return original(context, description);
  return Configure(call.slot.module, original, context, description);
}

inline void Install(HMODULE module) {
  configuration.Install(module, nullptr, nullptr, +[]() noexcept { return true; }, {"ffxConfigure"}, {},
      []<size_t Index>() { return std::array{reinterpret_cast<void*>(&ConfigureEntry<Index>)}; });
}

inline void Sweep() {
  configuration.Sweep();
  // A ReShade device callback may hold its device lock while another thread
  // holds runtime_mutex inside NGX. Stale contexts can wait for the next scan.
  RuntimeTryLock lock(runtime_mutex);
  if (!lock.owns_lock()) return;
  std::erase_if(contexts, [](const auto& pair) {
    if (api::hooks.Find(pair.second.module, pair.second.generation).module) return false;
    output_framerate::ObserveNativeFsrConfiguration(pair.second.generation, pair.first, 0, false, false, 0);
    fg::input::route.Forget(Source::FSR_FG, pair.first);
    return true;
  });
}

// Matches the public FFX API descriptor's complete prefix through frameID.
struct GenerateDispatch {
  Header header;
  void* commands;
  Resource color, outputs[4];
  uint32_t generated;
  bool reset;
  uint32_t transfer;
  float luminance[2];
  int32_t rectangle[4];
  uint64_t frame;
};

static_assert(offsetof(GenerateDispatch, generated) == 264 && offsetof(GenerateDispatch, frame) == 304);

inline uint64_t BeginDispatch(uint64_t generation, void* context, const Header* description) {
  if (description->type != sdk::DISPATCH_GENERATE) return 0;
  GenerateDispatch request;
  std::memcpy(&request, description, sizeof(request));
  const auto ticket = output_framerate::BeginNativeFsrGenerate(generation, reinterpret_cast<uintptr_t>(context), false,
      reinterpret_cast<uintptr_t>(request.color.image), request.frame);
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) TraceLoggingWrite(trace::Provider(), "NativeFsr31PassiveGenerate", TraceLoggingLevel(5),
      TraceLoggingUInt64(generation, "Provider"), TraceLoggingPointer(context, "Context"),
      TraceLoggingPointer(request.commands, "Commands"), TraceLoggingPointer(request.color.image, "Source"),
      TraceLoggingUInt64(request.frame, "Frame"), TraceLoggingUInt32(request.generated, "Generated"),
      TraceLoggingBool(request.reset, "Reset"), TraceLoggingUInt64(ticket, "OutputEpoch"));
#endif
  return ticket;
}

inline void Dispatched(uint64_t ticket, const Header* description, uint32_t result) {
  GenerateDispatch request;
  std::memcpy(&request, description, sizeof(request));
  uint32_t generated = result == 0 && request.commands && !request.reset && request.generated <= 4 ? request.generated : 0;
  for (uint32_t i = 0; i < generated; ++i) {
    if (!request.outputs[i].image || request.outputs[i].image == request.color.image) {
      generated = 0;
      break;
    }
  }
  auto recording = generated != 0 ? submission::ObservePassiveNativeForward(
      static_cast<ID3D12CommandList*>(request.commands)) : nullptr;
  output_framerate::ObserveNativeFsrGenerate(ticket, generated, SteadyNowNs(), std::move(recording));

}

inline constexpr api::FrameCallbacks kCallbacks{Created, Consume, Destroyed, BeginDispatch, Dispatched, ForwardedPrepare};

}  // namespace native_fg_input::ffx
