/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_video_capture.hpp"
#endif
#include "present_dx12.hpp"

// Included inside dlssnr.hpp's internal namespace, next to the foreground
// Present owner. The companion supplies a closed image, never a game list.
inline bool OtherFgOwnsTemporalOutput(const output_framerate::OutputIdentity& output);

namespace video {

using temporal_backend::VideoExtent;
using temporal_backend::VideoFrameDx12;

// When the requested size cannot attach the SR frontend, ask for it
// through the Carrier's ordinary Present and the same private scene offer.
inline void RequestSourceScreen(uint32_t width, uint32_t height, HWND startup = nullptr) noexcept {
  const auto requested = sr::ResolveRatio(sr::GameMode::NATIVE_AA, true);
  if (startup && (requested.Automatic() || !requested.EngineRatio())) return;
  const auto identity = bridge::ReadSourceIdentity();
  if (!identity) return;
  if (startup) {
    RECT client{};
    if (identity->output_window != reinterpret_cast<uintptr_t>(startup) || !GetClientRect(startup, &client)
        || client.right <= client.left || client.bottom <= client.top) return;
    width = static_cast<uint32_t>(client.right - client.left);
    height = static_cast<uint32_t>(client.bottom - client.top);
  }
  bridge::SceneDelivery* scene = nullptr;
  bridge::CurrentDepth({identity->generation, identity->sequence, identity->display_epoch}, &scene);
  if (scene) {
    scene->screen = bridge::ScreenRequest::For(width, height, requested.EngineRatio(), requested.Automatic());
  }
}

// Called at the same validated full-frame boundary as ordinary Present NR.
// Older companions and scaled outputs retain their existing final-color turn.
inline bool RunHostColor(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) noexcept {
  if (queue == nullptr || swapchain == nullptr || queue->get_device() == nullptr
      || queue->get_device() != swapchain->get_device()) return false;
  const auto api = queue->get_device()->get_api();
  if (api != reshade::api::device_api::d3d11 && api != reshade::api::device_api::d3d12) return false;
  auto* frontend = reinterpret_cast<IDXGISwapChain4*>(swapchain->get_native());
  if (!Attached(frontend) || !OwnsNr(SceneSrAttached(frontend))) return false;
  if (HoldingRuntimeLock() || !temporal_callbacks_active.load(std::memory_order_acquire)
      || shutting_down.load(std::memory_order_acquire) || !hooks_enabled.load() || NrYieldsToForeign()
      || teardown_pending.load() || !CurrentOrdinaryPresentAttempt(swapchain)) return true;
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
  }
  if (!module) return true;
  const bool dx12 = api == reshade::api::device_api::d3d12;
  const auto owns = (dx12 ? module->owns_frontend12 : module->owns_frontend11);
  if (!owns || !owns(frontend)) return true;
  temporal_backend::VideoHostColorDxgi route;
  UINT size = sizeof(route);
  if (FAILED(frontend->GetPrivateData(temporal_backend::VIDEO_HOST_COLOR_DXGI, &size, &route))
      || size != sizeof(route) || !route.run
      || !renodx::utils::directx::SameNativeObject(route.queue, reinterpret_cast<IUnknown*>(queue->get_native()))) return true;
  temporal_backend::ApplicationFrameIdentityDxgi source;
  size = sizeof(source);
  if (FAILED(frontend->GetPrivateData(temporal_backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &source))
      || size != sizeof(source) || !source.buffer_generation || !source.application_attempt) return true;
  const auto buffer = swapchain->get_current_back_buffer();
  Microsoft::WRL::ComPtr<IUnknown> application;
  if (FAILED(frontend->GetBuffer(swapchain->get_current_back_buffer_index(),
          dx12 ? __uuidof(ID3D12Resource) : __uuidof(ID3D11Texture2D),
          reinterpret_cast<void**>(application.GetAddressOf())))
      || !renodx::utils::directx::SameNativeObject(application.Get(), reinterpret_cast<IUnknown*>(buffer.handle))) return true;
  const InjectedCommandScope injected;
  if (dx12) queue->flush_immediate_command_list();
  route.run(frontend, source, application.Get());
  return true;
}

// Only the plain DXGI output borrows this from the frontend's video
// stage. Submitted and Present are serialized on that frontend.
struct DirectSubmission {
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t pending = 0;
  uint64_t previous = 0;
  bool hdr_upgrade = false;

  void Submitted(ID3D12Fence* producer, uint64_t value) noexcept {
    if (fence.Get() != producer) {
      fence = producer;
      previous = 0;
    }
    pending = producer && value != UINT64_MAX ? value : 0;
  }

  uint64_t Presented(HRESULT result, UINT flags, bool foreground) noexcept {
    if ((flags & DXGI_PRESENT_TEST) || result == DXGI_ERROR_WAS_STILL_DRAWING) return 0;
    const auto current = std::exchange(pending, 0);
    if (result != S_OK || !current || !foreground || (flags & (DXGI_PRESENT_RESTART | DXGI_PRESENT_DO_NOT_WAIT))) {
      previous = 0;
      return 0;
    }
    return std::exchange(previous, current);
  }
};

// The ordinary ReShade chain and the non-FG temporal presenter share the
// ownership checks. Only the latter has a distinct registered application.
inline bool ReadCarrierStamp(IDXGISwapChain3* physical, uintptr_t application, REFGUID engine_key,
                             bridge::DirectStamp* stamp) noexcept {
  const auto revision = fg_route_state.revision.load(std::memory_order_acquire);
  if (!revision || shutting_down.load(std::memory_order_acquire)
      || fg::xefg::InProxyPresent()
      || (independent_fg_enabled.load(std::memory_order_acquire) && RequestedIndependentFgEnabled())) return false;
  const auto frame = bridge::ReadSourceIdentity();
  HWND window = nullptr;
  if (!frame || !frame->display_epoch || frame->publisher_thread != GetCurrentThreadId()
      || !physical || physical->GetHwnd(&window) != S_OK || !bridge::OutputInForeground(window, *frame)) return false;
  const auto absent = [&](REFGUID key) {
    UINT bytes = 0;
    return physical->GetPrivateData(key, &bytes, nullptr) == DXGI_ERROR_NOT_FOUND;
  };
  if (!absent(temporal_backend::APPLICATION_FRAME_IDENTITY_DXGI)
      || !absent(temporal_backend::NVIDIA_VFG_PHYSICAL_OUTPUT) || !absent(engine_key)) return false;
  if (!application) application = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(physical));
  const auto output = output_framerate::MatchNativeSwapchain(application);
  if (!output || !output_framerate::IsCurrentOutput(output) || OtherFgOwnsTemporalOutput(output)
      || fg::xefg::ReadExternalOwner(output) != fg::xefg::ObservedOwner::NONE
      || !CurrentFgRouteRevision(revision)) return false;
  *stamp = {.physical = reinterpret_cast<uintptr_t>(physical), .registration = output.generation, .fg_revision = revision,
            .generation = frame->generation, .display_epoch = frame->display_epoch, .sequence = frame->sequence};
  return true;
}

struct DirectWindow {
  Microsoft::WRL::ComPtr<IDXGISwapChain4> chain;
  HWND window = nullptr;
  DirectSubmission* output = nullptr;
  HANDLE ready = nullptr;
  temporal_backend::presentmon_writer::CarrierTemporalBinding carrier;

  ~DirectWindow() {
    if (ready) CloseHandle(ready);
  }

  HRESULT Present(UINT sync, UINT flags) noexcept {
    return Finish(chain->Present(sync, flags), flags);
  }

  HRESULT PresentCarrier(UINT sync, UINT flags, const temporal_backend::WindowReceiptDx12* receipt,
                         REFGUID engine_key) noexcept {
    namespace writer = temporal_backend::presentmon_writer;
    if (!TraceLoggingProviderEnabled(writer::Provider(), 5, 0) || !carrier.application
        || !receipt || receipt->result != temporal_backend::WindowResult::DISABLED || receipt->generation_scheduled
        || (flags & ~static_cast<UINT>(DXGI_PRESENT_ALLOW_TEARING))) return Present(sync, flags);
    bridge::DirectStamp before, after;
    if (!ReadCarrierStamp(chain.Get(), carrier.application, engine_key, &before)
        || !carrier.Accepts(before.physical, before.generation, before.sequence)) return Present(sync, flags);
    writer::PresentReceipt call;
    call.Begin();
    const auto result = chain->Present(sync, flags);
    call.End();
    if (result == S_OK) {
      carrier.last_sequence = before.sequence;
      if (call && ReadCarrierStamp(chain.Get(), carrier.application, engine_key, &after) && before == after) {
        call.Publish(before.physical, result, writer::Role::BASE, before.display_epoch, before.sequence, 0,
                     writer::Backend::CARRIER_TEMPORAL_BASE);
      }
    }
    return Finish(result, flags);
  }

  HRESULT Finish(HRESULT result, UINT flags) noexcept {
    if (!output) return result;
    // Submit first. Overlap the current frame with the next simulation,
    // but avoid accumulating older copies ahead of the display.
    const auto wait = output->Presented(result, flags, bridge::OutputInForeground(window) && !IsIconic(window));
    if (wait && output->fence->GetCompletedValue() < wait) {
      if (!ready) ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      // This is a pacing hint, not a resource lifetime wait. Give up after
      // one 60 Hz interval. A late signal must not wake a future frame.
      if (ready && SUCCEEDED(output->fence->SetEventOnCompletion(wait, ready))
          && WaitForSingleObject(ready, 17) != WAIT_OBJECT_0) {
        CloseHandle(std::exchange(ready, nullptr));
      }
    }
    return result;
  }
};

inline temporal_backend::WindowResult DirectCreationFailure(const DirectSubmission* submission, HRESULT result) noexcept {
  // Only a rejected upgrade may retry the original SDR frontend.
  if (submission && submission->hdr_upgrade && temporal_backend::IsUnsupportedHdrOutput(result)) {
    return temporal_backend::WindowResult::INVALID_INPUT;
  }
  return temporal_backend::WindowResult::FAILED;
}

// A regular hardware swap chain remains the sole owner when FG is off.
// Frontends share their dirty-region, resize, retry and retirement logic.
inline constexpr temporal_backend::WindowFunctionsDx12 kDirectWindowFunctions{
    .create = +[](const temporal_backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
      using temporal_backend::WindowResult;
      if (!info || !info->factory || !info->window || !info->queue || !info->description || !owner || !output) {
        return WindowResult::INVALID_INPUT;
      }
      Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
      Microsoft::WRL::ComPtr<IDXGISwapChain1> native;
      const temporal_dxgi::InternalCreationScope scope(temporal_dxgi::internal_restrict_output);
      if (FAILED(info->factory->QueryInterface(IID_PPV_ARGS(&factory)))) return WindowResult::FAILED;
      auto* submission = static_cast<DirectSubmission*>(info->observer_context);
      const auto created = factory->CreateSwapChainForHwnd(info->queue, info->window, info->description, info->fullscreen,
                                                          temporal_dxgi::internal_restrict_output, &native);
      if (FAILED(created)) return DirectCreationFailure(submission, created);
      std::unique_ptr<DirectWindow> direct(new (std::nothrow) DirectWindow());
      if (!direct || FAILED(native.As(&direct->chain))) return WindowResult::FAILED;
      direct->window = info->window;
      if (!(info->description->Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)) {
        direct->output = submission;
      }
      direct->chain.CopyTo(output);
      *owner = direct.release();
      return WindowResult::READY;
    },
    .prepare = +[](void*, const temporal_backend::WindowFrameDx12*, temporal_backend::WindowReceiptDx12*) noexcept {
      return temporal_backend::WindowResult::DISABLED;
    },
    .disable = +[](void*) noexcept {},
    .observe_present = +[](void*, HRESULT) noexcept {},
    .begin_resize = +[](void* owner) noexcept {
      if (auto* output = static_cast<DirectWindow*>(owner)->output) *output = {};
    },
    .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return temporal_backend::WindowResult::READY; },
    .query = +[](void*, temporal_backend::WindowStatusDx12* status) noexcept { if (status) *status = {}; },
    .destroy = +[](void* owner) noexcept { delete static_cast<DirectWindow*>(owner); },
    .present = +[](void* owner, UINT sync, UINT flags, temporal_backend::WindowReceiptDx12*) noexcept {
      return static_cast<DirectWindow*>(owner)->Present(sync, flags);
    }};

// CreateFrontend invokes create synchronously. Each HDR retry gets a fresh
// binding. The companion retains neither the stack context nor the IDs.
inline temporal_backend::WindowResult OpenCarrierDirect(
    temporal_dxgi::CreateFrontendDx12 create, temporal_dxgi::CreateFrontendDx12Fn open, void** owner,
    IDXGISwapChain4** frontend, temporal_backend::PresentWindowDx12Fn present) noexcept {
  using temporal_backend::WindowResult;
  const auto source = bridge::ReadSourceIdentity();
  if (!source || source->publisher_thread != GetCurrentThreadId()
      || source->output_window != reinterpret_cast<uintptr_t>(create.window.window)) return open(&create, owner, frontend);
  struct Creation {
    void* submission;
    DirectWindow* physical = nullptr;
  } creation{create.window.observer_context};
  create.window.observer_context = &creation;
  create.functions.create = +[](const temporal_backend::CreateWindowDx12* info, void** configured,
                                IDXGISwapChain4** chain) noexcept {
    auto& binding = *static_cast<Creation*>(info->observer_context);
    auto request = *info;
    request.observer_context = binding.submission;
    const auto result = kDirectWindowFunctions.create(&request, configured, chain);
    if (result == WindowResult::READY) binding.physical = static_cast<DirectWindow*>(*configured);
    return result;
  };
  create.functions.present = present;
  const auto result = open(&create, owner, frontend);
  if (result == WindowResult::READY && *frontend && creation.physical) {
    auto& window = *creation.physical;
    window.carrier = {.application = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(*frontend)),
                      .physical = reinterpret_cast<uintptr_t>(window.chain.Get()), .generation = source->generation};
  }
  return result;
}

// Vulkan has already transferred the matching pair to this DIRECT queue.
// A nested Present must not inherit guides from a different swap chain.
class GuideScope {
 public:
  GuideScope(IDXGISwapChain4* frontend, const temporal_backend::OutputDx12* guides,
             temporal_backend::MotionSourceDx12 motion, temporal_backend::client::DepthBindingDx12 depth, bool reset,
             bool lite = false)
      : frontend_(frontend), previous_(std::exchange(current_, this)) {
    lite_ = lite;
    if (!guides) return;
    has_guides_ = true;
    delivery_.guides = *guides;
    delivery_.motion_source = motion;
    delivery_.depth_binding = depth;
    delivery_.reset = reset;
    delivery_.native_depth = depth == temporal_backend::client::DepthBindingDx12::NATIVE;
  }
  ~GuideScope() { current_ = previous_; }
  GuideScope(const GuideScope&) = delete;
  GuideScope& operator=(const GuideScope&) = delete;

  static const temporal_backend::client::Delivery* For(IDXGISwapChain4* frontend) noexcept {
    return current_ && current_->frontend_ == frontend && current_->has_guides_ ? &current_->delivery_ : nullptr;
  }

  static bool TakeLite(IDXGISwapChain4* frontend) noexcept {
    return current_ && current_->frontend_ == frontend && std::exchange(current_->lite_, false);
  }

 private:
  inline static thread_local GuideScope* current_ = nullptr;
  IDXGISwapChain4* frontend_;
  GuideScope* previous_;
  bool lite_ = false, has_guides_ = false;
  temporal_backend::client::Delivery delivery_;
};

inline void ObserveNrGuides(sr::video::Observation& observation, const PresentNrColorWrite& written,
                            VideoExtent grid, bool prefix_submitted) noexcept {
  using scene_feed::Source;
  // The older backend enum cannot express a reconstructed motion field.
  auto motion = written.scene_motion;
  if (motion == Source::NONE) {
    if (!written.motion_source) return;
    motion = scene_feed::MotionSource(*written.motion_source);
    if (motion == Source::NONE) motion = Source::NEUTRAL;
  }
  observation.nr_motion = motion == Source::GAME ? "native" : scene_feed::Name(motion);
  observation.flow_deferred = motion == Source::NVOF && prefix_submitted;
  if (grid.width && grid.height) {
    observation.guide_width = grid.width;
    observation.guide_height = grid.height;
  }
}

class Output final : public temporal_backend::VideoOutputDx12 {
  using State = sr::video::State;
  using Mode = sr::video::Mode;
  using Feature = sr::video::FeatureDx12;
  using Session = native_dlaa::SessionDx12;
  using Status = native_dlaa::Status;
  using Result = native_dlaa::Result;

 public:
  Output(ID3D12Device* device, sr::Api api, Mode mode, bool present_sr = false, bool native_scene = false)
      : device_(device), api_(api), mode_(mode), present_sr_(present_sr), native_scene_(native_scene) {}
  ~Output() {
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Retire(this);
#endif
    auto& published = present_sr_ ? sr::video::present_sr : sr::video::output;
    std::unique_lock lock(published.mutex);
    if (published.owner == this) {
      published.latest = {};
      published.owner = nullptr;
    }
  }
  ULONG AddRef() noexcept override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
  ULONG Release() noexcept override {
    const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (!remaining) delete this;
    return remaining;
  }

  VideoExtent Destination(HWND window, VideoExtent source, bool windowed) const noexcept override {
    if ((!present_sr_ && mode_ != Mode::FIT) || !window || !source.width || !source.height) return source;
    VideoExtent retained{};
    if (native_scene_ && scene_feed::engine::RetainedUnityOutput(window, source.width, source.height,
                                                                  retained.width, retained.height)) return retained;
    RECT rect{};
    if (windowed) {
      if (!GetClientRect(window, &rect)) return source;
    } else {
      MONITORINFO monitor{sizeof(MONITORINFO)};
      if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return source;
      rect = monitor.rcMonitor;
    }
    const auto width = rect.right - rect.left;
    const auto height = rect.bottom - rect.top;
    if (width <= static_cast<LONG>(source.width) || height <= static_cast<LONG>(source.height)) return source;
    // Keep the application's aspect ratio. Any letterboxing or stretch
    // remains the swap chain's responsibility, exactly as for the source.
    const auto scale = (std::min)(double(width) / source.width, double(height) / source.height);
    return {static_cast<UINT>(source.width * scale + .5), static_cast<UINT>(source.height * scale + .5)};
  }

  HRESULT Record(const VideoFrameDx12& frame) noexcept override {
    if (!frame.commands || !frame.input || !frame.output || !frame.queue || frame.input == frame.output) return E_INVALIDARG;
    signature_ = 0;
    HRESULT hr = E_FAIL;
    try {
      hr = Resolve(frame);
    } catch (...) {
      // The fallback overwrites any earlier NR write with the untouched base.
      nr_.DiscardWrite();
      guides_.Layers().exported = false;
      latest_.before = latest_.after = signature_ = 0;
      latest_.state = State::FAILED;
      hr = colors_.Fallback(frame, frame.input);
    }
    if (SUCCEEDED(hr) && frame.edit) {
      const auto& written = nr_.Written();
      *frame.edit = {.nr_edited = written.pass_count != 0, .reset = signature_ != accepted_signature_,
                     .nr_workload = written.workload};
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (SUCCEEDED(hr) && !present_sr_) video_capture::Record(this, frame, api_, latest_);
#endif
    if (FAILED(hr)) Submitted(nullptr, 0);
    return hr;
  }

  DirectSubmission* Direct() noexcept { return &direct_.emplace(); }

  void RetireBuffers() noexcept override {
    // A busy resize can still retry the closed image retained by the frontend.
    pre_color_.Reset();
    colors_.RetireBuffers();
    if (present_sr_) {
      upscale_.Retire();
      accepted_signature_ = 0;
      auto& published = sr::video::present_sr;
      std::unique_lock lock(published.mutex);
      if (published.owner == this) published.latest.accepted_ns = 0;
    }
  }

  void Submitted(ID3D12Fence* fence, uint64_t value) noexcept override {
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Submitted(this, fence, value);
#endif
    const auto scene = guides_.Scene();
    nr_.Submitted(fence, value, scene);
    guides_.Submitted(fence, value);
    const bool resolved = !present_sr_ || upscale_.Submitted(fence, value, latest_, scene);
    submitted_ = resolved && fence && value != 0 && value != UINT64_MAX;
    if (present_sr_) {
      guides_.DeliverLayers(scene, submitted_ ? fence : nullptr, value);
    }
    if (direct_) direct_->Submitted(fence, value);
    if (!submitted_) {
      latest_.state = State::FAILED;
      if (report_) report_->status.reason = latest_.reason = "submission_failed";
      Publish();
    }
    if (report_) {
      Report(report_->previous, report_->format, report_->space, report_->status);
      report_.reset();
    }
  }

  void Presented(HRESULT result) noexcept override {
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Presented(this, result);
#endif
    if (submitted_) nr_.Presented(result);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING || !std::exchange(submitted_, false)) return;
    if (SUCCEEDED(result) && result != S_OK) {
      if (present_sr_) Publish();
      return;
    }
    if (result == S_OK) {
      accepted_signature_ = signature_;
      if (latest_.state == State::ACTIVE) {
        ++latest_.accepted;
        if (latest_.restored_ui) ++latest_.clean_layer_accepted;
        if (present_sr_ && latest_.carrier.sequence) {
          const auto source = bridge::ReadSourceIdentity();
          if (source && CarrierFrameFor(*source) == latest_.carrier) {
            latest_.accepted_ns = SteadyNowNs();
            if (scene_feed::Enabled()) {
              bridge::SceneDelivery* scene = nullptr;
              bridge::CurrentDepth({source->generation, source->sequence, source->display_epoch}, &scene);
              if (scene) {
                const auto* facts = bridge::CurrentSceneFacts(scene->depth.key);
                scene->raster_requested = !bridge::ResolveCarrierPhase(scene->fields, facts).game;
                if (scene->screen.Ratio()) scene->screen.selection |= bridge::ScreenRequest::DELIVERED;
              }
            }
          }
        }
      }
    }
    if (FAILED(result)) latest_.state = State::FAILED;
    Publish();
  }

 private:
  void Publish() noexcept {
    auto& published = present_sr_ ? sr::video::present_sr : sr::video::output;
    std::unique_lock lock(published.mutex);
    published.owner = this;
    published.latest = latest_;
  }

  Status Prepare(const VideoFrameDx12& frame, DXGI_FORMAT format) {
    if (feature_) return feature_->Read();
    if (!session_) {
      if (api_ == sr::Api::DX11) {
        RuntimeLock lock(runtime_mutex);
        if (bridge.device12 != device_.Get()) return {.result = Result::UNSUPPORTED, .reason = "vsr_bridge_changed"};
        if (!bridge.dlaa_session) bridge.dlaa_session = std::make_shared<Session>();
        session_ = bridge.dlaa_session;
      } else {
        session_ = Session::ForDevice(temporal_backend::client::NATIVE_DEVICE_IDENTITY(device_.Get()));
        if (!session_) return {.result = Result::BUSY, .reason = "vsr_previous_device_retiring"};
      }
    }
    Status status{.result = Result::BUSY, .reason = "vsr_session_pending"};
    auto* runtime = session_->ReadVideo(&status);
    if (!runtime) {
      if (!session_->Started() && status.result == Result::BUSY) {
        sr::video::StartSessionDx12(session_.get(), device_.Get(), AddonDirectory(), api_);
      }
      return status;
    }
    native_recording_ = runtime->device.Get() != device_.Get();
    if (native_recording_) {
      auto* list = frame.commands;
      if (!renodx::utils::directx::NativeFromReShadeProxy(&list) || !runtime->CanRecord(list)) {
        return {.result = Result::UNSUPPORTED, .reason = "vsr_command_device_mismatch"};
      }
    }
    feature_ = Feature::Start(session_, runtime, {latest_.input_width, latest_.input_height},
                              {latest_.output_width, latest_.output_height},
                              format == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_FORMAT_R10G10B10A2_UNORM : format,
                              latest_.level);
    return feature_->Read();
  }

  HRESULT Resolve(const VideoFrameDx12& frame) {
    using namespace sr::video;
    const auto input = frame.input->GetDesc();
    const auto output = frame.output->GetDesc();
    const auto previous = latest_;
    const bool upscale = input.Width != output.Width || input.Height != output.Height;
    latest_ = {.state = State::OFF, .mode = mode_, .input_width = static_cast<uint32_t>(input.Width),
               .input_height = input.Height, .output_width = static_cast<uint32_t>(output.Width),
               .output_height = output.Height, .level = QualityLevel(upscale, quality.load()),
               .accepted = previous.accepted, .clean_layer_accepted = previous.clean_layer_accepted};
    const bool running = temporal_callbacks_active.load(std::memory_order_acquire)
        && hooks_enabled.load(std::memory_order_relaxed) && !shutting_down.load(std::memory_order_acquire);
    const bool active = running && (present_sr_ ? (native_scene_ ? SceneSrActive() : CarrierSrRequested()) : Requested());
    Status status{};
    if (present_sr_) {
      if (!active) upscale_.Disable();
      if (active && !native_scene_ && scene_feed::Enabled()) RequestSourceScreen(latest_.output_width, latest_.output_height);
      latest_.level = sr::QualityFromDimensions(latest_.input_width, latest_.input_height,
                                                latest_.output_width, latest_.output_height);
      latest_.preset = sr::ResolveSettings(sr::ReadSettings(), sr::GameMode::UNKNOWN,
          {latest_.input_width, latest_.input_height}, {latest_.output_width, latest_.output_height}).preset;
      latest_.reason = "off";
    } else if (active) {
      const auto hr = colors_.Prepare(frame);
      if (SUCCEEDED(hr)) {
        status = Prepare(frame, input.Format);
        latest_.state = status.result == Result::BUSY ? State::PREPARING
            : status.result == Result::UNSUPPORTED ? State::UNAVAILABLE : State::FAILED;
      } else {
        status = {.result = Result::UNSUPPORTED, .hresult = hr, .reason = "vsr_color_unavailable"};
        latest_.state = State::UNSUPPORTED;
      }
    }
    auto* source = frame.input;
    // While a different output filter is selected for the next startup,
    // the installed frontend still owns its Present NR turn.
    const bool owns_nr = running && OwnsNr(native_scene_);
    const bool lite_vk = owns_nr && api_ == sr::Api::VULKAN && LiteAutomatic();
    const bool allow_nr = !lite_vk || GuideScope::TakeLite(frame.application);
    const auto passes = owns_nr && allow_nr ? RequestedStagePlan().pass_count : 0u;
    const auto split = (std::min)(passes, passes_before.load());
    auto* layers = present_sr_ && active ? &guides_.Layers() : nullptr;
    const auto acquire = [&](bool after_video) -> const temporal_backend::client::Delivery* {
      return api_ == sr::Api::VULKAN ? GuideScope::For(frame.application)
                                     : guides_.Acquire(frame, after_video, layers ? device_.Get() : nullptr);
    };
    const auto* guides = split || (present_sr_ && active) ? acquire(false) : nullptr;
    if (!owns_nr) nr_.Reset();
    if (split) {
      // Never edit the retained complete base: a later dirty update may
      // still need pixels outside its region from this exact source image.
      const auto size = pre_color_ ? pre_color_->GetDesc() : D3D12_RESOURCE_DESC{};
      // ResizeBuffers drains this queue. A SourceSize change alone may
      // advance the generation without retiring the prior image.
      if (size.Width != input.Width || size.Height != input.Height || size.Format != input.Format) {
        const auto allocated = temporal_backend::AllocateVideoColor(device_.Get(),
            {latest_.input_width, latest_.input_height}, input.Format, pre_color_.ReleaseAndGetAddressOf());
        if (FAILED(allocated)) CountNrDecline(NrDeclineReason::kWorksetSetupFailed);
      }
      if (pre_color_) {
        latest_.before = nr_.Record(frame, pre_color_.Get(), {stage_plan::Stage::PRESENT, 0, split}, guides, false, 0,
                                    lite_vk, layers ? &layers->before : nullptr);
        if (latest_.before != 0) source = pre_color_.Get();
      }
    }
    if (present_sr_ && active) {
      // Also supplies the unmodified alpha and current-only pixels that the
      // RGB resolve intentionally leaves untouched. Never scale the NGX input.
      if (const auto hr = colors_.Fallback(frame, source); FAILED(hr)) return hr;
      const auto scene = guides_.Scene();
      status = upscale_.Record(frame, device_.Get(), source, guides, guides_.IntervalMs(),
          !accepted_signature_ || previous.before != latest_.before, latest_, layers, native_scene_, scene);
      latest_.reason = status.reason ? status.reason : "recorded";
      if (status.result == Result::READY) {
        latest_.state = State::ACTIVE;
        signature_ = 0x80000000u | (latest_.level << 8u) | static_cast<uint32_t>(latest_.preset);
      } else if (status.result == Result::BUSY || status.result == Result::REPEATED) {
        latest_.state = State::BUSY;
      } else {
        latest_.state = status.result == Result::UNSUPPORTED ? State::UNAVAILABLE : State::FAILED;
      }
    } else if (active && status.result == Result::READY) {
      ID3D12Resource* in = nullptr;
      ID3D12Resource* out = nullptr;
      if (SUCCEEDED(colors_.Encode(frame, source, &in, &out))) {
        auto* list = frame.commands;
        if (native_recording_) {
          renodx::utils::directx::NativeFromReShadeProxy(&list);
          renodx::utils::directx::NativeFromReShadeProxy(&in);
          renodx::utils::directx::NativeFromReShadeProxy(&out);
        }
        const auto amount = (std::min)(strength.load(), 100u);
        status = feature_->Record(list, in, out, latest_.level, amount * .01f);
        if (status.result == Result::READY && SUCCEEDED(colors_.Decode(frame, source))) {
          latest_.state = State::ACTIVE;
          // Reserve zero for the unfiltered fallback, regardless of why
          // it ran. Both NR and interpolation consume this color history.
          signature_ = (latest_.level << 8u) | amount;
        }
        if (status.result == Result::BUSY) latest_.state = State::BUSY;
      }
    }
    if (active) latest_.sdk_result = static_cast<uint32_t>(status.sdk);
    if (latest_.state != State::ACTIVE && !(present_sr_ && active)) {
      if (const auto hr = colors_.Fallback(frame, source); FAILED(hr)) return hr;
    }
    const bool post = split == latest_.before && passes > split;
    if (post && split == 0 && !guides) {
      guides = acquire(latest_.state == State::ACTIVE);
      if (frame.prefix && FAILED(frame.prefix->result)) return frame.prefix->result;
    }
    if (layers && latest_.state != State::ACTIVE) {
      // Fallback copied the base before the SR attempt. Preserve its
      // layer through the post group without reporting an SR evaluation.
      if (!upscale) layers->ForwardCopy(latest_.before != 0);
      else layers->exported = false;
    }
    if (post) {
      latest_.after = nr_.Record(frame, frame.output, {stage_plan::Stage::PRESENT, split, passes - split},
                                 guides, true, signature_, lite_vk, layers && layers->exported ? &layers->after : nullptr);
      if (layers && latest_.after && !layers->after.edited_hudless.texture) layers->exported = false;
    }
    ObserveNrGuides(latest_, nr_.Written(), present_sr_ ? VideoExtent{} : nr_.GuideSize(),
                    frame.prefix && frame.prefix->submitted);
    // Report the selected guides as consumed only after the SR queue submission.
    if (present_sr_ && latest_.state == State::ACTIVE) {
      report_ = PendingReport{previous, input.Format, frame.color_space, status};
    } else {
      Report(previous, input.Format, frame.color_space, status);
    }
    return latest_.state == State::ACTIVE ? S_OK : S_FALSE;
  }

  struct PendingReport {
    sr::video::Observation previous;
    DXGI_FORMAT format;
    DXGI_COLOR_SPACE_TYPE space;
    Status status;
  };

  void Report(const sr::video::Observation& previous, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE space,
              const Status& status) noexcept {
    if (previous.state != latest_.state || previous.level != latest_.level
        || previous.input_width != latest_.input_width || previous.input_height != latest_.input_height
        || previous.output_width != latest_.output_width || previous.output_height != latest_.output_height
        || previous.before != latest_.before || previous.after != latest_.after
        || previous.flow_deferred != latest_.flow_deferred || previous.reason != latest_.reason
        || previous.preset != latest_.preset || previous.sr_motion != latest_.sr_motion || previous.sr_depth != latest_.sr_depth
        || previous.measured_jitter != latest_.measured_jitter) {
      GuardHook([&] {
        const auto identity = feature_ ? feature_->Identity() : sr::RuntimeIdentity{};
        std::ostringstream message;
        message << (present_sr_ ? "Present DLSS SR " : "VSR ")
                << (api_ == sr::Api::DX12 ? "DX12" : api_ == sr::Api::DX11 ? "DX11" : "Vulkan")
                << " " << latest_.input_width << 'x' << latest_.input_height << " -> "
                << latest_.output_width << 'x' << latest_.output_height
                << " format=" << format << " space=" << space << " level=" << latest_.level
                << " NR=" << latest_.before << '+' << latest_.after
                << " motion=" << (present_sr_ ? latest_.sr_motion : latest_.nr_motion)
                << " grid=" << latest_.guide_width << 'x' << latest_.guide_height
                << " deferred_wait=" << latest_.flow_deferred
                << " result=" << (latest_.state == State::ACTIVE ? "recorded" : status.reason ? status.reason : "off")
                << " sdk=0x" << std::hex << latest_.sdk_result << " hr=0x" << status.hresult << std::dec;
        if (present_sr_) {
          message << " depth=" << latest_.sr_depth << " jitter=" << (latest_.measured_jitter ? "measured" : "experimental_zero")
                  << " preset=" << latest_.preset;
        }
        if (identity) message << " runtime=" << identity.major << '.' << identity.minor << '.' << identity.patch;
        Log(reshade::log::level::info, message.str());
      });
    }
  }

  std::atomic<ULONG> references_{1};
  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  const sr::Api api_;
  const Mode mode_;
  const bool present_sr_, native_scene_;
  PresentSr upscale_;
  std::shared_ptr<Session> session_;
  std::shared_ptr<Feature> feature_;
  bool native_recording_ = false;
  bool submitted_ = false;
  std::optional<DirectSubmission> direct_;
  uint32_t signature_ = 0, accepted_signature_ = 0;
  sr::video::Observation latest_;
  std::optional<PendingReport> report_;
  Microsoft::WRL::ComPtr<ID3D12Resource> pre_color_;
  ColorPass colors_;
  D3DGuides guides_;
  NrStages nr_;
};

inline Microsoft::WRL::ComPtr<Output> MakeOutput(ID3D12CommandQueue* queue, sr::Api api, bool native_scene = false) {
  Microsoft::WRL::ComPtr<Output> output;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (queue && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device)))
      && fg::PinRuntimeCallback()) {
    // The private Vulkan bridge never receives ReShade's D3D12 device
    // callback. Prime the codec libraries here, before NR takes runtime_mutex.
    if (api == sr::Api::VULKAN && hooks_enabled.load() && !HoldingRuntimeLock()) {
      NoteFirstDirectxInitialize();
      renodx::utils::directx::Initialize();
    }
    output.Attach(new Output(device.Get(), api, static_cast<sr::video::Mode>(sr::video::mode.load()),
                             native_scene || (api == sr::Api::DX12 && CarrierSrRequested()), native_scene));
  }
  return output;
}

}  // namespace video
