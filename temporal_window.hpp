/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Device and presentation boundaries for the independent DXGI owner. The
// feature remains usable without an NR runtime or a game SR feature.
inline std::atomic_bool temporal_callbacks_active{true};

struct Dx11PresentColorTurn {
  reshade::api::command_queue* queue = nullptr;
  reshade::api::swapchain* swapchain = nullptr;
  int64_t application_started_ns = 0;
  bool auto_fallback = false;
};

static std::shared_mutex dx11_present_color_registration_mutex;
static std::atomic_bool dx11_present_color_registered{false};
// Both callbacks run inside the same application Present event.
static thread_local std::vector<Dx11PresentColorTurn> dx11_present_color_turns;

static std::shared_mutex temporal_resource_device_install;
static detour_guard::Record temporal_resource_device_record;
static void* real_temporal_resource_device = nullptr;
static std::atomic_bool temporal_resource_device_installed{false};

static HRESULT STDMETHODCALLTYPE GetTemporalResourceDevice(
    ID3D12Resource* resource, REFIID iid, void** output) noexcept {
  using GetDevice = HRESULT(STDMETHODCALLTYPE*)(ID3D12Resource*, REFIID, void**);
  const auto forward = reinterpret_cast<GetDevice>(real_temporal_resource_device);
  if (iid != IID_IUnknown || output == nullptr) return forward(resource, iid, output);
  HMODULE caller = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(_ReturnAddress()), &caller)) return forward(resource, iid, output);
  std::array<wchar_t, MAX_PATH> filename{};
  const auto length = GetModuleFileNameW(caller, filename.data(), static_cast<DWORD>(filename.size()));
  if (length == 0 || length >= filename.size()) return forward(resource, iid, output);
  const auto slash = std::wstring_view(filename.data(), length).find_last_of(L"\\/");
  const auto* base_name = filename.data() + (slash == std::wstring_view::npos ? 0 : slash + 1);
  if (_wcsicmp(base_name, L"DirectML.dll") != 0) return forward(resource, iid, output);

  // The host examines the returned pointer as ID3D12Device. Windows can
  // return a separate canonical IUnknown, with no GetPrivateData slot.
  // Ask the host for the typed interface before returning the native
  // identity expected by DirectML's already supplied native device.
  *output = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Device> typed;
  const auto result = forward(resource, IID_PPV_ARGS(&typed));
  if (FAILED(result) || typed == nullptr) return (FAILED(result) ? result : E_NOINTERFACE);
  auto* native = typed.Get();
  renodx::utils::directx::NativeFromReShadeProxy(&native);
  return native->QueryInterface(iid, output);
}

inline bool OtherFgOwnsTemporalOutput(const output_framerate::OutputIdentity& output) {
  const auto native_mode = output_framerate::NativeMode(output);
  return (native_mode && *native_mode != 0) || fg::xefg::Enabled(output) || NativeOwnsPresentOutput(output, nullptr);
}

inline void ObserveTemporalApplication(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                                       int64_t application_started_ns = 0,
                                       Dx11PreEffectsFallback* dx11_pre_effects = nullptr) {
  if (queue == nullptr || swapchain == nullptr || queue->get_device() != swapchain->get_device()
      || queue->get_device() == nullptr || swapchain->get_back_buffer_count() == 0) return;
  const auto api = queue->get_device()->get_api();
  if (api != reshade::api::device_api::d3d12 && api != reshade::api::device_api::d3d11) return;
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
  }
  // Without the companion there is no consumer for the new source. Keep
  // the ordinary Present evidence and its existing adaptive path unchanged.
  if (module == nullptr) return;

  const auto color = swapchain->get_current_back_buffer();
  if (color.handle == 0) return;
  const auto output = output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain), color.handle);
  if (!output) return;
  if (api == reshade::api::device_api::d3d12
      && !temporal_resource_device_installed.load(std::memory_order_acquire)
      && (independent_fg_enabled.load(std::memory_order_relaxed) != 0
          || (enabled.load(std::memory_order_relaxed)
              && present_guides.load(std::memory_order_relaxed) == kPresentGuidesOptional))) {
    auto* resource = reinterpret_cast<ID3D12Resource*>(color.handle);
    void* get_device = (*reinterpret_cast<void***>(resource))[7];
    HMODULE host = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(get_device), &host)
        && GetProcAddress(host, "ReShadeRegisterAddon") != nullptr) {
      std::unique_lock lock(temporal_resource_device_install);
      if (!temporal_resource_device_installed.load(std::memory_order_relaxed) && fg::PinRuntimeCallback()
          && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(get_device), &host)) {
        // Anchor workers can retire after host callbacks are unregistered.
        // The code-only repair must remain reachable until process exit.
        real_temporal_resource_device = get_device;
        const std::array hooks{detour_guard::Hook{.name = "DirectML resource identity",
                                                  .real = &real_temporal_resource_device,
                                                  .detour = reinterpret_cast<void*>(&GetTemporalResourceDevice),
                                                  .record = &temporal_resource_device_record}};
        size_t failed = 0;
        temporal_resource_device_installed.store(detour_guard::AttachAll(hooks, &failed) == hooks.size(),
                                                 std::memory_order_release);
      }
    }
  }
  auto* frontend = reinterpret_cast<IDXGISwapChain4*>(swapchain->get_native());
  bool own_window = false;
  if (independent_fg_enabled.load(std::memory_order_relaxed) != 0) {
    const auto owns = (api == reshade::api::device_api::d3d12 ? module->owns_frontend12 : module->owns_frontend11);
    own_window = owns != nullptr && owns(frontend);
  }
  const bool provider_consumer = api == reshade::api::device_api::d3d12
                                 && independent_fg_enabled.load(std::memory_order_relaxed) != 0
                                 && fg::xefg::HasSourceTemporalFeed(output);
  uint32_t width = 0, height = 0;
  if (api == reshade::api::device_api::d3d12) {
    const auto desc = reinterpret_cast<ID3D12Resource*>(color.handle)->GetDesc();
    if (desc.Width > UINT32_MAX || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return;
    width = static_cast<uint32_t>(desc.Width);
    height = desc.Height;
  } else {
    D3D11_TEXTURE2D_DESC desc{};
    reinterpret_cast<ID3D11Texture2D*>(color.handle)->GetDesc(&desc);
    width = desc.Width;
    height = desc.Height;
  }
  if (width == 0 || height == 0) return;
  const auto space = swapchain->get_color_space();
  const auto now = (application_started_ns != 0 ? application_started_ns : SteadyNowNs());
  if (api == reshade::api::device_api::d3d11) {
    auto* native = reinterpret_cast<ID3D11Device*>(queue->get_device()->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&native);
    temporal_media::mf::PollBody(native);
  }
  bool capture_pre_effects = false;
  {
    RuntimeLock lock(runtime_mutex);
    auto& stream = present_streams[swapchain];
    if (stream.application_output != output) {
      stream.application_output = output;
      stream.application_sequence = 0;
      stream.application_time_ns = 0;
      stream.application_interval_ms = 0.f;
      stream.temporal_source.Reset();
      stream.temporal_fg_status.reset();
      stream.temporal_fg_status_ns = 0;
      stream.prepared_fg_motion = {};
      stream.temporal_fg_motion = {};
    }
    // The host excludes DXGI TEST and retries for an already prepared
    // DO_NOT_WAIT attempt. The downstream physical FG swaps never reenter it.
    ++stream.application_sequence;
    const int64_t previous_application = stream.application_time_ns;
    stream.application_time_ns = now;
    if (previous_application != 0 && now > previous_application) {
      stream.application_interval_ms = static_cast<float>(now - previous_application) / 1'000'000.f;
    }
    stream.temporal_fg_owner = own_window && !OtherFgOwnsTemporalOutput(output);
    stream.temporal_provider_consumer = provider_consumer;
    stream.temporal_frontend = (stream.temporal_fg_owner ? reinterpret_cast<uintptr_t>(frontend) : 0);
    stream.temporal_media_ticket = {};
    stream.temporal_delivery.edited = false;
    stream.temporal_delivery.nr_used_estimated_guides = false;
    stream.temporal_source_pending = false;
    auto& body_delivery = stream.temporal_body_delivery;
    if (body_delivery.guides.body_readback != nullptr && body_delivery.fence != nullptr) {
      const auto completed = body_delivery.fence->GetCompletedValue();
      if (completed == UINT64_MAX) {
        body_delivery.guides = {};
      } else if (completed >= body_delivery.value) {
        const auto source = body_delivery.guides.media_body;
        temporal_media::BodyEvidence evidence{
            .valid_mask = UINT64_MAX, .observed_ns = source.observed_ns, .sample = source.sample};
        const D3D12_RANGE read{0, sizeof(evidence.luminance)};
        const D3D12_RANGE unchanged{0, 0};
        void* values = nullptr;
        auto* readback = body_delivery.guides.body_readback;
        if (SUCCEEDED(readback->Map(0, &read, &values))) {
          std::copy_n(static_cast<const float*>(values), evidence.luminance.size(), evidence.luminance.begin());
          readback->Unmap(0, &unchanged);
          temporal_media::registry.ObserveBody({source.resource, 0}, evidence);
        }
        body_delivery.guides = {};
      }
    }
    const bool nr_present = enabled.load(std::memory_order_relaxed)
                            && hook_point.load(std::memory_order_relaxed) == kHookPresent;
    if (!stream.temporal_fg_owner && !stream.temporal_provider_consumer) {
      stream.standalone_submission.RetireCompleted(&stream.standalone_guides);
    }
    if (!stream.temporal_fg_owner && !stream.temporal_provider_consumer && !nr_present) {
      stream.temporal_source.Reset();
      stream.temporal_source_new = false;
      stream.temporal.reset();
      stream.temporal_delivery = {};
      stream.temporal_media_route.reset();
      stream.temporal_body_submission.RetireCompleted(&stream.temporal_body_delivery);
      return;
    }
    const temporal_guides::Frame application{.output = output,
                                             .source = {.kind = present_frame_policy::SourceKind::APPLICATION,
                                                        .source = output.swapchain,
                                                        .generation = output.generation,
                                                        .sequence = stream.application_sequence,
                                                        .output_epoch = output.generation},
                                             .time = {.ticks = now},
                                             .region = {.width = width, .height = height},
                                             .encoding = (space == reshade::api::color_space::hdr10_pq ? temporal_guides::Encoding::PQ
                                                          : space == reshade::api::color_space::scrgb  ? temporal_guides::Encoding::SCRGB
                                                                                                       : temporal_guides::Encoding::SDR)};
    const temporal_media::Resource media_resource{color.handle, 0};
    stream.temporal_media_source = temporal_media::registry.Resolve(media_resource, application);
    if (!stream.temporal_media_source.associated) {
      stream.temporal_media_route.reset();
      if (const auto media = temporal_media::registry.Inspect(media_resource);
          media && !media->metadata.public_pts && !media->body_evidence) {
        stream.temporal_source_new = false;
        stream.temporal_source_pending = true;
        if (api == reshade::api::device_api::d3d12 && body_delivery.guides.body_readback == nullptr) {
          auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
          renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
          const auto color_space = (space == reshade::api::color_space::hdr10_pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                    : space == reshade::api::color_space::scrgb  ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
          const InjectedCommandScope injected;
          // This backbuffer got the identified media body in native queue
          // order. Sample before NR and effects; do not advance flow while
          // the body fingerprint is in flight.
          stream.temporal_body_submission.Submit(native_queue, {.color = reinterpret_cast<ID3D12Resource*>(color.handle), .color_space = color_space, .visible_x = media->visible.x, .visible_y = media->visible.y, .visible_width = media->visible.width, .visible_height = media->visible.height, .media_body = {.resource = color.handle, .sample = media->metadata.sample, .observed_ns = now}},
                                                 {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &body_delivery);
        }
        return;
      }
    }
    stream.temporal_media_due = {};
    if (stream.temporal_media_source.associated) {
      LARGE_INTEGER counter{}, frequency{};
      if (QueryPerformanceCounter(&counter) && QueryPerformanceFrequency(&frequency)) {
        stream.temporal_media_due = stream.temporal_media_timing.Map(
            stream.temporal_media_source, counter.QuadPart, frequency.QuadPart);
      }
    } else {
      stream.temporal_media_timing = {};
    }
    const auto observed = stream.temporal_source.Observe(stream.temporal_media_source.frame);
    stream.temporal_source_new = observed == temporal_guides::Observation::NEW_FRAME;
    if (stream.temporal_source_new && !stream.temporal_source.pair.continuous) {
      ++stream.temporal_epoch;
    }
    if (api == reshade::api::device_api::d3d11) {
      const bool nr_guides = nr_present && present_guides.load(std::memory_order_relaxed) == kPresentGuidesOptional;
      const auto& guide_context = (nr_present && stream.temporal_delivery.context != nullptr
                                       ? stream.temporal_delivery.context : stream.standalone_guides.context);
      stream.temporal_media_ticket = temporal_media::early_dx11::Observe(
          stream.temporal_media_source, stream.temporal_source.pair, stream.temporal_source_new,
          space == reshade::api::color_space::srgb && (nr_guides || stream.temporal_fg_owner),
          guide_context, &stream.temporal_media_route);
    }
    const auto sequence = stream.temporal_source.pair.current.source.sequence;
    capture_pre_effects = stream.temporal_fg_owner && stream.temporal_source_new
                          && api == reshade::api::device_api::d3d11
                          && !stream.temporal_delivery.HasGuides(stream.temporal_epoch, sequence);
    if (capture_pre_effects && dx11_pre_effects != nullptr && nr_present) {
      *dx11_pre_effects = {.module = module, .frontend = frontend,
                           .generation = stream.temporal_epoch, .sequence = sequence};
      capture_pre_effects = false;
    }
  }
  if (capture_pre_effects) {
    std::shared_lock module_lock(temporal_backend::client::modules.mutex);
    const auto module = temporal_backend::client::modules.current;
    module_lock.unlock();
    if (module != nullptr && module->capture_pre_effects11 != nullptr) {
      const InjectedCommandScope injected;
      module->capture_pre_effects11(frontend);
    }
  }
}

inline void OnDx11PresentColor(
    reshade::api::command_queue* queue,
    reshade::api::swapchain* swapchain,
    const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  const auto found = std::ranges::find_if(dx11_present_color_turns.rbegin(), dx11_present_color_turns.rend(),
      [queue, swapchain](const Dx11PresentColorTurn& turn) { return turn.queue == queue && turn.swapchain == swapchain; });
  if (found == dx11_present_color_turns.rend()) return;
  const auto turn = *found;
  dx11_present_color_turns.erase(std::next(found).base());
  if (!temporal_callbacks_active.load(std::memory_order_acquire)
      || shutting_down.load(std::memory_order_acquire)) return;

  Dx11PreEffectsFallback fallback;
  GuardHook([&] { ObserveTemporalApplication(queue, swapchain, turn.application_started_ns, &fallback); });
  GuardHook([&] {
    RunPresentPath(queue, swapchain, turn.auto_fallback, OrdinaryPresentColorTurn::AFTER_PRODUCERS, nullptr, &fallback);
    if (!fallback.Needed(nullptr)) return;
    {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(swapchain);
      if (stream == present_streams.end()) return;
      const auto& frame = stream->second;
      if (frame.temporal_frontend != reinterpret_cast<uintptr_t>(fallback.frontend)
          || frame.temporal_epoch != fallback.generation
          || frame.temporal_source.pair.current.source.sequence != fallback.sequence
          || frame.temporal_delivery.edited
          || !fallback.Needed(&frame.temporal_delivery)
          || frame.standalone_guides.HasGuides(fallback.generation, fallback.sequence)) return;
    }
    // When NR leaves the app color alone, the original is still available
    // until this callback returns to ReShade's effects and overlay.
    const InjectedCommandScope injected;
    fallback.Capture();
  });
  if (PresentHookServes()) {
    last_present_steady_ns.store(SteadyNowNs(), std::memory_order_relaxed);
  }
}

inline bool FillTemporalWindowFrame(
    PresentStream* stream, const temporal_backend::client::Delivery& delivery, temporal_backend::WindowFrameDx12* frame) {
  const auto& pair = stream->temporal_source.pair;
  const auto sequence = pair.current.source.sequence;
  const bool guides_current = delivery.HasGuides(stream->temporal_epoch, sequence);
  const bool observed_media = stream->temporal_media_source.associated && !stream->temporal_media_source.metadata.public_pts;
  if (!guides_current && !observed_media) return false;
  frame->source_epoch = stream->temporal_epoch;
  frame->source_sequence = sequence;
  frame->color_version = ++stream->temporal_color_version;
  frame->nr_edited = stream->temporal_delivery.edited;
  frame->media = {.identified = stream->temporal_media_source.associated,
                  .observed_timing = observed_media,
                  .base_due_qpc = stream->temporal_media_due.base_due_qpc,
                  .clock = stream->temporal_media_due.clock};
  frame->discontinuity = !pair.continuous;
  frame->frame_time_ms = stream->application_interval_ms;
  if (const auto duration = stream->temporal_media_source.metadata.duration_100ns;
      stream->temporal_media_source.associated && duration && *duration > 0) {
    frame->frame_time_ms = static_cast<float>(*duration) / 10'000.f;
  }
  const auto current = pair.current.time.Seconds();
  const auto previous = pair.previous.time.Seconds();
  if (current) {
    frame->source_time_ns = static_cast<int64_t>(*current * 1'000'000'000.L);
  }
  if (pair.continuous && current && previous) {
    frame->frame_time_ms = static_cast<float>((*current - *previous) * 1000.L);
  }
  const auto& guides = delivery.guides;
  if (guides_current && guides.motion_ready && guides.depth_ready) {
    frame->motion = guides.motion;
    frame->depth = guides.depth;
    frame->motion_scale_x = static_cast<float>(guides.width);
    frame->motion_scale_y = static_cast<float>(guides.height);
    frame->enabled = frame->frame_time_ms > 0.f;
  }
  return frame->enabled || observed_media;
}

inline bool PrepareIndependentWindow(
    IDXGISwapChain4* chain, const temporal_backend::Dx11SourceFrame* bridge_frame, temporal_backend::WindowFrameDx12* frame) {
  if (!temporal_callbacks_active.load(std::memory_order_acquire) || independent_fg_enabled.load(std::memory_order_relaxed) == 0) {
    return false;
  }
  RuntimeLock lock(runtime_mutex);
  const auto entry = std::ranges::find_if(present_streams, [chain](const auto& item) {
    return item.second.temporal_frontend == reinterpret_cast<uintptr_t>(chain);
  });
  if (entry == present_streams.end()) return false;
  auto& stream = entry->second;
  stream.prepared_fg_motion = {};
  const auto& pair = stream.temporal_source.pair;
  if (stream.temporal_source_pending || !temporal_guides::Known(pair.current)) return false;
  const auto sequence = pair.current.source.sequence;
  auto* delivery = &stream.temporal_delivery;
  if (!delivery->HasGuides(stream.temporal_epoch, sequence)) {
    delivery = &stream.standalone_guides;
  }
  if (bridge_frame != nullptr && bridge_frame->pre_effects_color != nullptr
      && stream.temporal_source_new && !delivery->HasGuides(stream.temporal_epoch, sequence)) {
    // FG-only analysis reads the earlier scene snapshot, not the finished
    // color to be presented. The frontend keeps it until this queue read.
    const InjectedCommandScope injected;
    stream.standalone_submission.Submit(bridge.queue, {.color = bridge_frame->pre_effects_color, .color_state = bridge_frame->pre_effects_state, .color_space = bridge_frame->pre_effects_color_space, .source_generation = stream.temporal_epoch, .source_sequence = sequence, .reset = !pair.continuous, .visible_x = pair.current.region.x, .visible_y = pair.current.region.y, .visible_width = pair.current.region.width, .visible_height = pair.current.region.height},
                                        {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, delivery,
                                        bridge_frame->pre_effects_fence, bridge_frame->pre_effects_value,
                                        &stream.temporal_media_ticket, RequestedTemporalNvof(), RequestedAmdAnalysisSettings());
  }
  const bool prepared = FillTemporalWindowFrame(&stream, *delivery, frame);
  if (prepared && frame->enabled && frame->motion != nullptr && frame->motion == delivery->guides.motion
      && delivery->motion_source != temporal_backend::MotionSourceDx12::UNAVAILABLE) {
    stream.prepared_fg_motion = {.epoch = frame->source_epoch, .sequence = frame->source_sequence,
                                 .source = delivery->motion_source};
  }
  return prepared;
}

inline bool SubmitOptiTemporalFrame(const fg::xefg::SourceTemporalAccess& access, UINT flags,
                                    const DXGI_PRESENT_PARAMETERS* parameters) noexcept {
  if (access.swapchain == nullptr || access.queue == nullptr || !access.output || access.source_owner == 0
      || (flags & DXGI_PRESENT_TEST) != 0 || !temporal_callbacks_active.load(std::memory_order_acquire)) {
    return false;
  }
  const auto retire = [&access]() noexcept {
    temporal_backend::opti_ffx::Retire(access.source_owner);
    return false;
  };
  if (independent_fg_enabled.load(std::memory_order_relaxed) == 0 || access.native_guides) return retire();
  if (parameters != nullptr
      && (parameters->DirtyRectsCount != 0 || parameters->pScrollRect != nullptr || parameters->pScrollOffset != nullptr)) {
    // The existing owner must close a partial image before it can be used
    // as this frame's full interpolation color.
    return retire();
  }
  try {
    Microsoft::WRL::ComPtr<IDXGISwapChain3> chain;
    Microsoft::WRL::ComPtr<ID3D12Resource> color;
    if (FAILED(access.swapchain->QueryInterface(IID_PPV_ARGS(&chain)))
        || FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color)))
        || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get())) != access.backbuffer) {
      return retire();
    }
    temporal_backend::WindowFrameDx12 frame{.final_color = color.Get(), .enabled = false};
    temporal_backend::client::Delivery retained;
    {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(reinterpret_cast<const void*>(access.source_owner));
      if (stream != present_streams.end() && stream->second.application_output == access.output
          && stream->second.temporal_provider_consumer && !stream->second.temporal_source_pending
          && temporal_guides::Known(stream->second.temporal_source.pair.current)) {
        auto& current = stream->second;
        const auto& source = current.temporal_source.pair.current;
        retained = (current.temporal_delivery.HasGuides(current.temporal_epoch, source.source.sequence)
                        ? current.temporal_delivery
                        : current.standalone_guides);
        if (FillTemporalWindowFrame(&current, retained, &frame) && frame.enabled) {
          frame.color_space = (source.encoding == temporal_guides::Encoding::PQ      ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                               : source.encoding == temporal_guides::Encoding::SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                     : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
          frame.producer_fence = retained.fence.Get();
          frame.producer_value = retained.value;
        }
      }
    }
    // Retire outside runtime_mutex; the SDK's Disable callback can revisit
    // the ordinary runtime while releasing its previous color and guides.
    if (!frame.enabled) return retire();
    const auto result = temporal_backend::opti_ffx::Submit(access, frame);
    if (result == temporal_backend::WindowResult::READY || result == temporal_backend::WindowResult::WARMING) return true;
  } catch (...) {
  }
  return retire();
}

// Read only under runtime_mutex, from the selected application's actual owner.
inline std::optional<temporal_backend::WindowResult> ReadIndependentDxgiStatus(
    const output_framerate::OutputIdentity& output, int64_t now) {
  if (!output || output.view != 0) return {};
  const auto entry = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
  if (entry == present_streams.end()) return {};
  const auto& stream = entry->second;
  if (stream.application_output != output || !stream.temporal_fg_owner || stream.temporal_fg_status_ns <= 0
      || now < stream.temporal_fg_status_ns
      || now - stream.temporal_fg_status_ns > gpu_timers::internal::kSampleAgeNs) return {};
  return stream.temporal_fg_status;
}

inline const char* IndependentFgStatusText(temporal_backend::WindowResult status) {
  switch (status) {
    case temporal_backend::WindowResult::READY: return "Ready";
    case temporal_backend::WindowResult::DISABLED: return "Off";
    case temporal_backend::WindowResult::INVALID_INPUT: return "Unsupported";
    case temporal_backend::WindowResult::FAILED: return "not running";
    case temporal_backend::WindowResult::MEDIA_BASE_ONLY: return ui::text::kIndependentFgMediaBaseOnly;
    case temporal_backend::WindowResult::WARMING:
    case temporal_backend::WindowResult::REPEATED: return "Waiting for first valid frame";
  }
  return "FG activity unconfirmed";
}

template <typename Source>
inline void AfterIndependentWindowFrame(
    const Source* source, const temporal_backend::WindowReceiptDx12* receipt, HRESULT result, void*) noexcept {
  if (source == nullptr || receipt == nullptr || result == DXGI_STATUS_OCCLUDED
      || result == DXGI_ERROR_WAS_STILL_DRAWING || receipt->result == temporal_backend::WindowResult::REPEATED) return;
  GuardHook([&] {
    RuntimeLock lock(runtime_mutex);
    const auto entry = std::ranges::find_if(present_streams, [source](const auto& item) {
      return item.second.temporal_frontend == reinterpret_cast<uintptr_t>(source->application);
    });
    if (entry == present_streams.end() || !entry->second.temporal_fg_owner) return;
    using temporal_backend::WindowResult;
    auto status = receipt->result;
    if (result != S_OK) {
      status = WindowResult::FAILED;
    } else if (status == WindowResult::READY && (!receipt->first_color_read_submitted || !receipt->generation_scheduled)) {
      // An accepted base alone only describes the application Present.
      status = WindowResult::WARMING;
    }
    const auto prepared = std::exchange(entry->second.prepared_fg_motion, {});
    std::optional<temporal_backend::MotionSourceDx12> motion;
    const bool same_source = receipt->source_epoch == entry->second.temporal_epoch
        && receipt->source_sequence == entry->second.temporal_source.pair.current.source.sequence;
    if (result == S_OK && same_source && receipt->first_color_read_submitted && receipt->generation_scheduled
        && prepared.epoch == receipt->source_epoch && prepared.sequence == receipt->source_sequence) {
      motion = prepared.source;
    } else if (result == S_OK && status == WindowResult::DISABLED) {
      motion = temporal_backend::MotionSourceDx12::UNAVAILABLE;
    }
    entry->second.temporal_fg_motion = {.source = motion, .observed_ns = SteadyNowNs(),
                                        .configuration = configuration_generation.load()};
    entry->second.temporal_fg_status = status;
    entry->second.temporal_fg_status_ns = SteadyNowNs();
  });
}

inline HRESULT CreateIndependentDxgi(
    const temporal_dxgi::FactoryRequest* request, IDXGISwapChain4** output, void*) noexcept {
  using namespace temporal_backend;
  if (request == nullptr || output == nullptr || request->description == nullptr || request->window == nullptr
      || request->device_or_queue == nullptr || !temporal_callbacks_active.load(std::memory_order_acquire)
      || !hooks_enabled.load(std::memory_order_relaxed) || independent_fg_enabled.load(std::memory_order_relaxed) == 0) return S_FALSE;
  try {
    // An upstream FG provider can reach the native factory through ReShade's
    // trampoline. Its own creation must not acquire a second presenting owner.
    // A provider DLL merely loaded in the process does not claim this call.
    const auto provider_is_creating = [](const void* address) {
      HMODULE caller = nullptr;
      if (address == nullptr
          || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 static_cast<LPCWSTR>(address), &caller)) return false;
      std::array<wchar_t, MAX_PATH> file{};
      const auto length = GetModuleFileNameW(caller, file.data(), static_cast<DWORD>(file.size()));
      if (length == 0 || length == file.size()) return false;
      const auto name = std::filesystem::path(file.data()).filename();
      return _wcsicmp(name.c_str(), L"libxess_fg.dll") == 0
             || _wcsicmp(name.c_str(), L"nvngx_dlssg.dll") == 0
             || _wcsicmp(name.c_str(), L"sl.dlss_g.dll") == 0
             || _wcsicmp(name.c_str(), L"amd_fidelityfx_dx12.dll") == 0
             || _wcsicmp(name.c_str(), INDEPENDENT_FFX_DX12_DLL) == 0;
    };
    if (provider_is_creating(request->call_origin)) return S_FALSE;
    std::array<void*, 12> stack{};
    const auto depth = CaptureStackBackTrace(1, static_cast<DWORD>(stack.size()), stack.data(), nullptr);
    if (std::any_of(stack.begin(), stack.begin() + depth, provider_is_creating)) return S_FALSE;
    std::shared_ptr<client::Module> module;
    {
      std::shared_lock lock(client::modules.mutex);
      module = client::modules.current;
    }
    if (module == nullptr) return S_FALSE;
    // The Opti public FFX input still uses its canonical basename; this owner uses the pinned signed image.
    const auto library = module->assets / INDEPENDENT_FFX_DX12_DLL;
    CreateWindowDx12 window{.factory = request->factory, .window = request->window, .description = request->description, .fullscreen = request->fullscreen, .library_path = library.c_str()};
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    void* owner = nullptr;
    WindowResult result = WindowResult::INVALID_INPUT;
    if (SUCCEEDED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&queue)))
        && module->create_frontend12 != nullptr) {
      // The loaded Opti public input can answer before its SDK context exists.
      // Let that selected route retain the factory; Nexus will supply the
      // finished application color at the verified source Present instead.
      if (temporal_backend::opti_ffx::UsesPublicFfxInput()) return S_FALSE;
      window.queue = queue.Get();
      const temporal_dxgi::CreateFrontendDx12 create{.window = window, .functions = module->window, .callbacks = {.prepare = +[](const temporal_dxgi::Dx12SourceFrame* source, WindowFrameDx12* frame, void*) noexcept {
                                                                                                                    try {
                                                                                                                      return PrepareIndependentWindow(source->application, nullptr, frame);
                                                                                                                    } catch (...) {
                                                                                                                      return false;
                                                                                                                    }
                                                                                                                  },
                                                                                                                  .submitted = AfterIndependentWindowFrame<temporal_dxgi::Dx12SourceFrame>,
                                                                                                                  .context = &temporal_callbacks_active}};
      result = module->create_frontend12(&create, &owner, output);
    } else if (module->create_frontend11 != nullptr) {
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
      if (FAILED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&device)))) return S_FALSE;
      device->GetImmediateContext(context.GetAddressOf());
      if (context == nullptr || EnsureBridgeUp(context.Get(), false) != kBridgeReady
          || !renodx::utils::directx::SameNativeObject(bridge.device11_base, device.Get())) return S_FALSE;
      window.queue = bridge.queue;
      const CreateFrontendDx11 create{.application_device = bridge.device11_base,
                                      .application_context = bridge.context_native,
                                      .bridge_device = bridge.device12,
                                      .window = window,
                                      .callbacks = {.prepare = +[](const Dx11SourceFrame* source, WindowFrameDx12* frame, void*) noexcept {
                                                      try {
                                                        return PrepareIndependentWindow(source->application, source, frame);
                                                      } catch (...) {
                                                        return false;
                                                      }
                                                    },
                                                    .submitted = AfterIndependentWindowFrame<Dx11SourceFrame>,
                                                    .context = &temporal_callbacks_active}};
      result = module->create_frontend11(&create, &owner, output);
    }
    if (result != WindowResult::READY || *output == nullptr) return S_FALSE;
    // A host may unregister the add-on while an application still owns the
    // frontend. The companion supplies a process-local lease for that vtable,
    // independent of the add-on's replaceable callback registration.
    if (module->retain_frontend_module != nullptr) module->retain_frontend_module();
    return S_OK;
  } catch (...) {
    return S_FALSE;
  }
}

inline bool OnCreateTemporalDevice(reshade::api::device_api api, uint32_t&) {
  if (!hooks_enabled.load(std::memory_order_relaxed)) return false;
  if (independent_fg_enabled.load(std::memory_order_relaxed) != 0
      && (api == reshade::api::device_api::d3d12 || api == reshade::api::device_api::d3d11)
      && !bridge_creating_device) {
    GuardHook([] {
      temporal_backend::client::Load();
      std::shared_ptr<temporal_backend::client::Module> module;
      {
        std::shared_lock lock(temporal_backend::client::modules.mutex);
        module = temporal_backend::client::modules.current;
      }
      if (module != nullptr) {
        temporal_dxgi::InstallFactoryCallbacks({.create = CreateIndependentDxgi, .context = &temporal_callbacks_active});
      }
    });
  }
  return false;
}

inline void OnTemporalHostUnload() {
  {
    std::scoped_lock lock(dx11_present_color_registration_mutex);
    temporal_callbacks_active.store(false, std::memory_order_release);
    dx11_present_color_registered.store(false, std::memory_order_release);
  }
  temporal_dxgi::UninstallFactoryCallbacks();
  fg::xefg::ConfigureSourceTemporalFeed(nullptr, nullptr);
  temporal_backend::opti_ffx::Stop();
  temporal_media::mf::Uninstall();
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::unique_lock lock(temporal_backend::client::modules.mutex);
    module = std::move(temporal_backend::client::modules.current);
  }
  if (module != nullptr) {
    if (module->clear_frontends11 != nullptr) module->clear_frontends11(&temporal_callbacks_active);
    if (module->clear_frontends12 != nullptr) module->clear_frontends12(&temporal_callbacks_active);
  }
}

inline void RecordStandaloneD3D12Source(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) {
  if (independent_fg_enabled.load(std::memory_order_relaxed) == 0 || queue == nullptr || swapchain == nullptr
      || queue->get_device() == nullptr || queue->get_device()->get_api() != reshade::api::device_api::d3d12) return;
  RuntimeLock lock(runtime_mutex);
  const auto entry = present_streams.find(swapchain);
  if (entry == present_streams.end()) return;
  auto& stream = entry->second;
  if ((!stream.temporal_fg_owner && !stream.temporal_provider_consumer) || !stream.temporal_source_new
      || stream.temporal_source_pending || stream.temporal_delivery.edited) return;
  const auto& pair = stream.temporal_source.pair;
  const auto sequence = pair.current.source.sequence;
  if (stream.temporal_delivery.HasGuides(stream.temporal_epoch, sequence)) return;
  auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
  renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
  const auto space = (pair.current.encoding == temporal_guides::Encoding::PQ      ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                      : pair.current.encoding == temporal_guides::Encoding::SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                  : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  const InjectedCommandScope injected;
  stream.standalone_submission.Submit(native_queue, {.color = reinterpret_cast<ID3D12Resource*>(swapchain->get_current_back_buffer().handle), .color_state = D3D12_RESOURCE_STATE_PRESENT, .color_space = space, .source_generation = stream.temporal_epoch, .source_sequence = sequence, .reset = !pair.continuous, .visible_x = pair.current.region.x, .visible_y = pair.current.region.y, .visible_width = pair.current.region.width, .visible_height = pair.current.region.height},
                                      {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.standalone_guides,
                                      nullptr, 0, nullptr, RequestedTemporalNvof(), RequestedAmdAnalysisSettings());
}
