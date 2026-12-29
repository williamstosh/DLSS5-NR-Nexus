/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in dlssnr.hpp's internal namespace, after the video stage.
namespace hdr_output {

using temporal_backend::HdrTargetDx12;
using temporal_backend::VideoFrameDx12;
using Microsoft::WRL::ComPtr;

inline constexpr hdr::Encoding NativeEncoding(DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE space) noexcept {
  if (format == DXGI_FORMAT_R10G10B10A2_UNORM && space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
    return hdr::Encoding::HDR10;
  }
  if (format == DXGI_FORMAT_R16G16B16A16_FLOAT && space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) {
    return hdr::Encoding::SCRGB;
  }
  return hdr::Encoding::UNKNOWN;
}

inline constexpr bool EncodedSdr(DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE space) noexcept {
  return space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
      && (format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM
          || format == DXGI_FORMAT_R10G10B10A2_UNORM);
}

inline constexpr bool AllowsFgTransport(const DXGI_SWAP_CHAIN_DESC1& description) noexcept {
  return !description.Stereo
      && !(description.Flags & (DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT));
}

struct SourceSignal {
  DXGI_COLOR_SPACE_TYPE space;
  hdr::Encoding encoding;
  uint32_t flags;
  bool shader_hdr;
  bool effect_sdr;
};

inline constexpr SourceSignal ResolveSourceSignal(DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE declared,
                                                  hdr::external::Encoding external) noexcept {
  auto space = declared;
  if (external == hdr::external::Encoding::PQ) space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  if (external == hdr::external::Encoding::SCRGB) space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  const bool shader_hdr = external == hdr::external::Encoding::PQ || external == hdr::external::Encoding::SCRGB;
  const bool effect_sdr = hdr::external::IsSdr(external);
  uint32_t flags = 0;
  if (effect_sdr) {
    space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    switch (external) {
      case hdr::external::Encoding::LINEAR_SDR: flags = 1; break;
      case hdr::external::Encoding::GAMMA22: flags = 2; break;
      case hdr::external::Encoding::BT1886: flags = 4; break;
      default: break;
    }
  }
  auto encoding = NativeEncoding(format, space);
  // Only a completed explicit receipt can establish PQ on a lower-bit-depth
  // effect target whose game declaration does not establish native HDR.
  if ((external == hdr::external::Encoding::PQ && EncodedSdr(format, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709))
      || (format == DXGI_FORMAT_R16G16B16A16_FLOAT && space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)) {
    encoding = hdr::Encoding::HDR10;
  }
  return {space, encoding, flags, shader_hdr, effect_sdr};
}

inline constexpr bool SameHdrTransport(const SourceSignal& source, const HdrTargetDx12& target) noexcept {
  return source.encoding != hdr::Encoding::UNKNOWN && source.space == target.color_space;
}

inline constexpr hdr::Encoding ObservedInputEncoding(DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE space) noexcept {
  if (const auto native = NativeEncoding(format, space); native != hdr::Encoding::UNKNOWN) return native;
  if (EncodedSdr(format, space)) return hdr::Encoding::SDR;
  // ReShade can return the actual typeless/sRGB resource of an SDR backbuffer.
  // The declared G22 source semantics establish SDR, but retain the raw format.
  if (space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
      && (format == DXGI_FORMAT_R8G8B8A8_TYPELESS || format == DXGI_FORMAT_B8G8R8A8_TYPELESS
          || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
          || format == DXGI_FORMAT_R10G10B10A2_TYPELESS)) return hdr::Encoding::SDR;
  return hdr::Encoding::UNKNOWN;
}

inline constexpr HdrTargetDx12 TargetFor(hdr::Encoding encoding) noexcept {
  if (encoding == hdr::Encoding::HDR10) return {};
  if (encoding == hdr::Encoding::SCRGB) {
    return {.format = DXGI_FORMAT_R16G16B16A16_FLOAT, .color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709};
  }
  return {.format = DXGI_FORMAT_UNKNOWN, .color_space = DXGI_COLOR_SPACE_CUSTOM};
}

inline bool SupportsTarget(ID3D12Device* device, DXGI_FORMAT format) noexcept {
  D3D12_FEATURE_DATA_FORMAT_SUPPORT support{.Format = format};
  constexpr auto required = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_RENDER_TARGET
                            | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
  return device && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
      && (support.Support1 & required) == required;
}

inline bool Attached(IDXGISwapChain* application, HdrTargetDx12* attached = nullptr) noexcept {
  HdrTargetDx12 target;
  UINT size = sizeof(target);
  if (!application || FAILED(application->GetPrivateData(temporal_backend::HDR_OUTPUT_DXGI, &size, &target))
      || size != sizeof(target)) return false;
  if (attached) *attached = target;
  return true;
}

// Decide whether a source HUD can be used after the display pass. Missing
// declarations do not themselves prove a conversion. The actual writer
// resolves overrides from effects after this early observation.
inline constexpr bool ChangesLayerColor(DXGI_FORMAT input, reshade::api::color_space space,
                                        const HdrTargetDx12& target) noexcept {
  using Space = reshade::api::color_space;
  if (input != DXGI_FORMAT_UNKNOWN && input != target.format) return true;
  if (space == Space::hdr10_pq) return target.color_space != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  if (space == Space::scrgb) return target.color_space != DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  return space != Space::unknown;
}

inline void Declined(hdr::State state, const char* reason) {
  auto& status = hdr::published;
  std::unique_lock lock(status.mutex);
  // A secondary window or a capability probe cannot replace a live output.
  if (status.owner == nullptr) {
    status.unwrapped_source = 0;
    status.unwrapped_generation = 0;
    status.latest = {.state = state, .reason = reason};
  }
}

// The native game presenter can declare HDR after factory creation. This
// observes only compatible application-buffer formats, not the selected
// Windows desktop mode or the game's requested configuration.
inline void ObserveUnwrappedGameSource(uintptr_t source, uint64_t generation,
                                      reshade::api::color_space space, DXGI_FORMAT format,
                                      uint32_t width, uint32_t height) noexcept {
  if (!hdr::Requested() || !source || !generation || !width || !height) return;
  auto& status = hdr::published;
  std::unique_lock lock(status.mutex, std::try_to_lock);
  if (!lock || status.owner != nullptr) return;
  const bool pq = space == reshade::api::color_space::hdr10_pq && format == DXGI_FORMAT_R10G10B10A2_UNORM;
  const bool scrgb = space == reshade::api::color_space::scrgb && format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  const uint32_t encoding = pq ? static_cast<uint32_t>(hdr::Encoding::HDR10)
                            : scrgb ? static_cast<uint32_t>(hdr::Encoding::SCRGB) : 0u;
  auto state = scrgb ? hdr::State::PRESERVED : encoding ? hdr::State::NATIVE : hdr::State::NOT_ATTACHED;
  const auto observed_space = space == reshade::api::color_space::hdr10_pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
      : space == reshade::api::color_space::scrgb ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
      : space == reshade::api::color_space::srgb ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 : DXGI_COLOR_SPACE_CUSTOM;
  const auto input_encoding = static_cast<uint32_t>(ObservedInputEncoding(format, observed_space));
  auto reason = scrgb ? "native_game_color_unconfirmed" : encoding ? "native_game_hdr_input"
      : input_encoding == static_cast<uint32_t>(hdr::Encoding::SDR) ? "native_game_sdr_unattached" : "native_game_color_unconfirmed";
  // Passive source diagnostics must not erase a failed HDR startup or an
  // inactive Windows HDR decision while the same native chain is observed.
  if (!encoding && (!status.unwrapped_source || status.unwrapped_source == source)
      && (status.latest.state == hdr::State::FAILED || status.latest.state == hdr::State::NO_HDR_DISPLAY)) {
    state = status.latest.state;
    reason = status.latest.reason;
  }
  // UI may be drawn before this frame's final effect callback. Preserve the
  // previous completed receipt until FinishPresent decides the next frame.
  if (status.unwrapped_source == source && status.unwrapped_generation == generation
      && status.latest.state == hdr::State::EXTERNAL && status.latest.output == encoding
      && status.latest.input_format == static_cast<uint32_t>(format) && status.latest.width == width
      && status.latest.height == height) return;
  if (status.unwrapped_source == source && status.unwrapped_generation == generation
      && status.latest.state == state && status.latest.output == encoding
      && status.latest.output_format == (encoding ? static_cast<uint32_t>(format) : 0u) && status.latest.width == width
      && status.latest.height == height && status.latest.reason == reason
      && status.latest.input_encoding == input_encoding && status.latest.input_format == static_cast<uint32_t>(format)
      && status.latest.input_color_space == static_cast<uint32_t>(observed_space)) return;
  status.unwrapped_source = source;
  status.unwrapped_generation = generation;
  status.latest = {.state = state, .output = encoding,
                   .width = width, .height = height, .reason = reason,
                   .output_format = encoding ? static_cast<uint32_t>(format) : 0u,
                   .input_encoding = input_encoding, .input_format = static_cast<uint32_t>(format),
                   .input_color_space = static_cast<uint32_t>(observed_space),
                   .input_sdr_transfer = input_encoding == static_cast<uint32_t>(hdr::Encoding::SDR) ? 1u : 0u};
}

inline void ForgetUnwrappedGameSource(uintptr_t source) noexcept {
  if (!source) return;
  auto& status = hdr::published;
  std::unique_lock lock(status.mutex);
  if (status.owner != nullptr || status.unwrapped_source != source) return;
  status.unwrapped_source = 0;
  status.unwrapped_generation = 0;
  status.latest = {};
}

class Output final : public temporal_backend::HdrOutputDx12 {
  using State = hdr::State;
  using Backend = hdr::Backend;
  using Result = native_dlaa::Result;

 public:
  Output(ID3D12Device* device, sr::Api api, HdrTargetDx12 target,
         HWND window = nullptr, hdr::DisplayBrightness display = {}, bool ordinal_receipt = false,
         bool native_sl_transport = false, bool transport_only = false)
      : device_(device), api_(api), target_(target), native_sl_transport_(native_sl_transport),
        transport_only_(transport_only), window_(window), brightness_(window, display) {
    if (!transport_only_) ObserveEffects();
    latest_.output = static_cast<uint32_t>(NativeEncoding(target.format, target.color_space));
    latest_.requested_output = latest_.output;  // Negotiated target, not a user preference.
    latest_.output_format = static_cast<uint32_t>(target.format);
    latest_.ordinal_receipt = ordinal_receipt;
  }

  ~Output() {
    if (observing_effects_) hdr::external::attached_outputs.fetch_sub(1, std::memory_order_relaxed);
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Retire(this);
#endif
    auto& published = hdr::published;
    std::unique_lock lock(published.mutex);
    if (published.owner == this) {
      published.owner = nullptr;
      published.latest = {};
    }
  }

  ULONG AddRef() noexcept override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
  ULONG Release() noexcept override {
    const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (!remaining) delete this;
    return remaining;
  }
  HdrTargetDx12 Target() const noexcept override {
    ObserveEffects();
    return target_;
  }

  HRESULT Initialize() noexcept {
    return pass_.Prepare(device_.Get(), target_.format);
  }

  hdr::DisplayBrightness ObserveDisplay(IDXGISwapChain* application, uint64_t generation) noexcept {
    return brightness_.Read(application, generation);
  }

  video::DirectSubmission* Direct() noexcept {
    auto& submission = direct_.emplace();
    submission.hdr_upgrade = true;
    return &submission;
  }

  HRESULT Record(const VideoFrameDx12& frame, temporal_backend::HdrEdit* edit) noexcept override {
    return RecordImpl(frame, edit, nullptr, nullptr);
  }

  HRESULT RecordHostGui(const temporal_backend::HdrHostGuiFrameDx12& request,
                        temporal_backend::HdrHostGuiResultDx12* result) noexcept {
    if (!result) return E_INVALIDARG;
    *result = {};
    const auto& full = request.full;
    if (native_sl_transport_ || !full.input || !full.output || !request.clean_input || !request.source_gui
        || (request.clean_hdr == nullptr) != (request.linear_gui == nullptr)
        || full.input == request.clean_input || request.clean_input == request.clean_hdr
        || request.clean_input == request.linear_gui || request.clean_input == full.output
        || request.clean_input == request.source_gui) return S_FALSE;
    const auto src = full.input->GetDesc();
    const auto clean = request.clean_input->GetDesc();
    if (clean.Dimension != src.Dimension || clean.Width != src.Width || clean.Height != src.Height
        || clean.Format != src.Format || clean.DepthOrArraySize != 1 || clean.MipLevels != 1
        || clean.SampleDesc.Count != 1 || (clean.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) return S_FALSE;
    // First use of a frontend slot can ask whether it needs the expensive
    // output images. The original same-domain copy must not allocate them.
    if (!request.clean_hdr) {
      const auto external_source = api_ == sr::Api::VULKAN ? hdr::external::vulkan_source
          : hdr::external::Source{window_, reinterpret_cast<uint64_t>(full.application_color)};
      const auto external = hdr::external::Peek(external_source);
      const auto signal = ResolveSourceSignal(clean.Format, full.color_space, external);
      const bool actual_sdr = external != hdr::external::Encoding::UNCONFIRMED
          && (EncodedSdr(clean.Format, signal.space)
              || (signal.effect_sdr && clean.Format == DXGI_FORMAT_R16G16B16A16_FLOAT));
      if (SameHdrTransport(signal, target_) || (signal.encoding == hdr::Encoding::UNKNOWN && !actual_sdr)
          || full.output->GetDesc().Format != target_.format
          || !temporal_backend::SupportsHdrSource(request.gui_space)) return S_FALSE;
      // No output, status mutation, timer, model or external consumption.
      return temporal_backend::HDR_HOST_GUI_NEED_TARGETS;
    }
    auto frame = full;
    frame.input = request.clean_input;
    frame.output = request.clean_hdr;
    return RecordImpl(frame, &result->edit, &request, &result->linear_gui_recorded);
  }

  HRESULT RecordImpl(const VideoFrameDx12& frame, temporal_backend::HdrEdit* edit,
                     const temporal_backend::HdrHostGuiFrameDx12* gui, bool* linear_gui_recorded) noexcept {
    if (!frame.commands || !frame.queue || !frame.input || !frame.output || !edit) return E_INVALIDARG;
    ObserveEffects();
    const auto input = frame.input->GetDesc();
    const auto prior = latest_;
    const auto effective_target = native_sl_transport_ && input.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
        ? TargetFor(hdr::Encoding::SCRGB) : target_;
    const auto external_source = api_ == sr::Api::VULKAN ? hdr::external::vulkan_source
        : hdr::external::Source{window_, reinterpret_cast<uint64_t>(frame.application_color)};
    const auto same_domain = [&](hdr::external::Encoding external) {
      return SameHdrTransport(ResolveSourceSignal(input.Format, frame.color_space, external), effective_target);
    };
    // A verified raw same-domain copy keeps the original full B and old
    // stored-domain GUI identity. Never consume its external receipt here.
    if (gui && same_domain(hdr::external::Peek(external_source))) return S_FALSE;
    const auto display = ObserveDisplay(frame.application, frame.buffer_generation);
    const bool display_peak = display.hdr_active && display.peak_nits;
    const auto settings = (transport_only_
        ? hdr::Settings{.backend = Backend::OFF, .peak_nits = (display_peak ? display.peak_nits : hdr::FALLBACK_PEAK_NITS),
                        .paper_white_nits = hdr::DEFAULT_PAPER_WHITE_NITS}
        : hdr::ReadSettings(display));
    hdr::HostGuiDomainDx12::Parameters gui_parameters{};
    if (gui) {
      // Preflight both actual target resources and the captured layer domain
      // before consuming any external or model state. S_FALSE permits one
      // ordinary full-B processing pass without repeating an expensive model.
      const auto target_encoding = NativeEncoding(effective_target.format, effective_target.color_space);
      const auto gui_encoding = gui->gui_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ? hdr::Encoding::SDR
          : gui->gui_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? hdr::Encoding::HDR10
          : gui->gui_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ? hdr::Encoding::SCRGB : hdr::Encoding::UNKNOWN;
      gui_parameters = {.source_encoding = static_cast<uint32_t>(gui_encoding),
          .source_sdr_flags = gui->gui_sdr_flags, .paper_white_nits = static_cast<float>(settings.paper_white_nits),
          .target_encoding = static_cast<uint32_t>(target_encoding)};
      if (native_sl_transport_) return S_FALSE;
      if (const auto status = gui_domain_.Prepare(gui->full, frame.output, gui->source_gui,
                                                  gui->linear_gui, gui_parameters); FAILED(status)) {
        if (const auto removed = device_->GetDeviceRemovedReason(); FAILED(removed)) return removed;
        return S_FALSE;
      }
    }
    bool deferred = false;
    const auto external = gui
        ? hdr::external::ConsumeUnless(external_source, same_domain, &deferred)
        : hdr::external::Consume(external_source);
    if (deferred) return S_FALSE;
    const auto signal = ResolveSourceSignal(input.Format, frame.color_space, external);
    latest_.output = static_cast<uint32_t>(NativeEncoding(effective_target.format, effective_target.color_space));
    latest_.output_format = static_cast<uint32_t>(effective_target.format);
    if (native_sl_transport_) latest_.requested_output = latest_.output;
    latest_.display = display;
    latest_.peak_source = (transport_only_ ? (display_peak ? hdr::PeakSource::DISPLAY : hdr::PeakSource::FALLBACK)
                                           : hdr::ResolvePeak(latest_.display, settings.backend).source);
    latest_.width = static_cast<UINT>(input.Width);
    latest_.height = input.Height;
    latest_.peak_nits = settings.peak_nits;
    latest_.paper_white_nits = settings.paper_white_nits;
    latest_.sdk_result = 0;
    latest_.d3d12_hresult = 0;
    latest_.state = State::ACTIVE;
    latest_.reason = "converted";
    // The single pass writes the downstream target directly unless a real
    // upstream linear HDR resource (such as TrueHDR) is consumed.
    latest_.internal_encoding = latest_.output;
    latest_.internal_format = latest_.output_format;
    hdr::PassSettings shader{
        .mode = static_cast<uint32_t>(settings.backend), .output = latest_.output,
        .peak_nits = static_cast<float>(settings.peak_nits),
        .paper_white_nits = static_cast<float>(settings.paper_white_nits),
        .highlight_strength = settings.highlights * .01f,
        .saturation = settings.saturation * .01f, .contrast = settings.contrast * .01f,
        .hud_protection = settings.hud_protection * .01f,
        .hans_strength = settings.hans_strength * .01f};
    ID3D12Resource* auxiliary = nullptr;
    const auto source_space = signal.space;
    const bool shader_hdr = signal.shader_hdr;
    const bool effect_sdr = signal.effect_sdr;
    const auto source_encoding = signal.encoding;
    shader.flags = signal.flags;
    latest_.input_format = static_cast<uint32_t>(input.Format);
    latest_.input_color_space = static_cast<uint32_t>(source_space);
    const bool sdr_source = external != hdr::external::Encoding::UNCONFIRMED
        && (EncodedSdr(input.Format, source_space)
            || (effect_sdr && input.Format == DXGI_FORMAT_R16G16B16A16_FLOAT));
    latest_.input_encoding = external == hdr::external::Encoding::UNCONFIRMED ? 0u
        : static_cast<uint32_t>(sdr_source ? hdr::Encoding::SDR : source_encoding);
    latest_.input_sdr_transfer = !sdr_source ? 0u : shader.flags == 1 ? 2u : shader.flags == 2 ? 3u : shader.flags == 4 ? 4u : 1u;
    if (source_encoding == hdr::Encoding::UNKNOWN && !sdr_source) {
      latest_.state = State::FAILED;
      latest_.reason = "hdr_source_color_unconfirmed";
      latest_.internal_encoding = latest_.internal_format = 0;
      latest_.accepted = 0;
      latest_.gpu_ms = -1.f;
      Publish();
      return DXGI_ERROR_UNSUPPORTED;
    }
    timer_.Begin(device_.Get(), frame);
    if (source_encoding != hdr::Encoding::UNKNOWN) {
      latest_.internal_encoding = static_cast<uint32_t>(source_encoding);
      latest_.internal_format = static_cast<uint32_t>(input.Format);
      // A game or add-on can enable HDR after the initial SDR swap chain.
      // Do not change its tone curve, luminance, saturation or reference white.
      const bool unconfirmed = !shader_hdr && (source_encoding == hdr::Encoding::SCRGB
          || external == hdr::external::Encoding::UNCONFIRMED);
      latest_.state = shader_hdr ? State::EXTERNAL : unconfirmed ? State::PRESERVED : State::NATIVE;
      latest_.reason = shader_hdr ? "external_hdr_effect" : unconfirmed ? "hdr_source_color_unconfirmed" : "hdr_input";
      shader.mode = (source_space == effective_target.color_space ? 7u
                     : source_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? 5u : 6u);
    } else if (latest_.display.monitor && !latest_.display.hdr_active) {
      shader.mode = 0;
      latest_.state = State::NO_HDR_DISPLAY;
      latest_.reason = "windows_hdr_inactive";
    } else if (settings.backend == Backend::OFF) {
      // Keep the signal on the already-created HDR chain. The next
      // swap-chain creation can return the application's original format.
      shader.mode = 0;
      latest_.state = State::OFF;
      latest_.reason = "reference_white";
    } else if (settings.backend == Backend::TRUEHDR) {
      native_dlaa::Status status;
      try {
        if (api_ == sr::Api::DX11 && !bridge_session_) {
          RuntimeLock lock(runtime_mutex);
          if (bridge.device12 == device_.Get()) {
            if (!bridge.dlaa_session) bridge.dlaa_session = std::make_shared<native_dlaa::SessionDx12>();
            bridge_session_ = bridge.dlaa_session;
          }
        }
        if (api_ == sr::Api::DX11 && !bridge_session_) {
          status = {.result = Result::UNSUPPORTED, .reason = "truehdr_bridge_changed"};
        } else {
          status = neural_.Prepare(device_.Get(), AddonDirectory(), bridge_session_, api_ == sr::Api::VULKAN);
        }
        if (status.result == Result::READY && !neural_output_) {
          const auto hr = temporal_backend::AllocateVideoColor(device_.Get(), {latest_.width, latest_.height},
              DXGI_FORMAT_R16G16B16A16_FLOAT, &neural_output_, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
          if (FAILED(hr)) {
            status = {.hresult = hr, .reason = "truehdr_texture"};
          } else {
            const auto desc = neural_output_->GetDesc();
            neural_bytes_ = device_->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
          }
        }
        auto* neural_input = frame.input;
        if (status.result == Result::READY && (shader.flags != 0 || input.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)) {
          // The producer has established relative SDR, but the SDK only
          // consumes encoded normalized RGB. Use one queue-owned 10-bit
          // canonical SDR surface; never relabel linear FP16 as HDR or sRGB.
          if (!truehdr_input_) {
            const auto hr = temporal_backend::AllocateVideoColor(device_.Get(), {latest_.width, latest_.height},
                DXGI_FORMAT_R10G10B10A2_UNORM, &truehdr_input_, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
            if (FAILED(hr)) {
              status = {.hresult = hr, .reason = "truehdr_input_texture"};
            } else {
              const auto desc = truehdr_input_->GetDesc();
              truehdr_input_bytes_ = device_->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
            }
          }
          if (status.result == Result::READY) {
            auto normalized = frame;
            normalized.output = truehdr_input_.Get();
            const auto hr = truehdr_input_pass_.Record(normalized, {.mode = 8, .output = 1, .flags = shader.flags});
            if (FAILED(hr)) {
              status = {.hresult = hr, .reason = "truehdr_input_transfer"};
            } else {
              neural_input = truehdr_input_.Get();
            }
          }
        }
        if (status.result == Result::READY) {
          status = neural_.Record(frame.commands, neural_input, neural_output_.Get(),
              hdr::truehdr::Settings::FromPaperWhite(settings.contrast, settings.saturation,
                                                     settings.paper_white_nits, settings.peak_nits));
        }
      } catch (...) {
        status = {.reason = "truehdr_unavailable"};
      }
      latest_.sdk_result = static_cast<uint32_t>(status.sdk);
      latest_.d3d12_hresult = static_cast<uint32_t>(status.hresult);
      if (status.result == Result::READY) {
        auxiliary = neural_output_.Get();
        latest_.internal_encoding = static_cast<uint32_t>(hdr::Encoding::SCRGB);
        latest_.internal_format = static_cast<uint32_t>(DXGI_FORMAT_R16G16B16A16_FLOAT);
      } else {
        // A failed or warming feature has not produced a usable image.
        // Still encode this frame correctly for the physical HDR surface.
        shader.mode = 1;
        latest_.state = (status.result == Result::BUSY ? State::PREPARING : State::FALLBACK);
        latest_.reason = (status.reason ? status.reason : "truehdr_unavailable");
      }
    }
    auto result = pass_.Record(frame, shader, auxiliary);
    if (FAILED(result) && shader.mode == 2) {
      shader.mode = 1;
      latest_.state = State::FALLBACK;
      latest_.reason = "hans_unavailable";
      result = pass_.Record(frame, shader);
    }
    if (result == S_OK && gui) {
      // The only HDR/NGX evaluation above consumed actual C. Complete B
      // and the absolute linear UI payload are produced by the same pass.
      gui_domain_.RecordPrepared(gui->full, frame.output, gui->source_gui, gui->linear_gui, gui_parameters);
      *linear_gui_recorded = true;
    }
    latest_.shader_mode = shader.mode;
    latest_.backend = (shader.mode <= 3 ? shader.mode : 0u);
    latest_.scratch_bytes = pass_.ScratchBytes() + neural_bytes_ + truehdr_input_bytes_;
    const bool changed = latest_.state != prior.state || latest_.shader_mode != prior.shader_mode
                         || latest_.width != prior.width || latest_.height != prior.height || settings != settings_
                         || latest_.display != prior.display || latest_.peak_source != prior.peak_source
                         || latest_.internal_encoding != prior.internal_encoding || latest_.internal_format != prior.internal_format
                         || latest_.input_encoding != prior.input_encoding || latest_.input_format != prior.input_format
                         || latest_.input_color_space != prior.input_color_space
                         || latest_.input_sdr_transfer != prior.input_sdr_transfer;
    if (changed) {
      ++generation_;
      latest_.accepted = 0;
      latest_.gpu_ms = -1.f;
      settings_ = settings;
    }
    const auto elapsed = timer_.End(frame.commands, generation_);
    if (elapsed >= 0.f) latest_.gpu_ms = elapsed;
    *edit = {.peak_nits = shader.peak_nits, .reset = generation_ != accepted_generation_,
             .gui_identity = !gui && temporal_backend::HdrPreservesHostGui(SUCCEEDED(result), shader.mode, input.Format,
                               frame.output->GetDesc().Format, source_space, frame.color_space, effective_target.color_space)};
    if (FAILED(result)) {
      latest_.state = State::FAILED;
      latest_.reason = "hdr_record_failed";
      Publish();
      return result;
    }
    // Capture the actual pass, including a possible HAnS fallback. A separate
    // GUI, an effect that changed the input domain, or the neural model's
    // private auxiliary texture cannot be replayed on the game's clean image.
    if (frame.application && !native_sl_transport_ && !edit->gui_identity) {
      RuntimeLock lock(runtime_mutex);
      for (auto& [_, stream] : present_streams) {
        if (stream.temporal_frontend != reinterpret_cast<uintptr_t>(frame.application)) continue;
        stream.layer_color_changed = true;
        stream.layer_transport = {.source_format = input.Format};
        if (!gui && !auxiliary && source_space == frame.color_space && !effect_sdr) {
          stream.layer_transport.settings = shader;
        }
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    auto captured = frame;
    if (gui) captured.output = gui->full.output;
    video_capture::Record(this, captured, api_, latest_, effective_target,
                          shader_hdr || effect_sdr ? std::optional{source_space} : std::nullopt);
#endif
    return result;
  }

  void Submitted(ID3D12Fence* fence, uint64_t value) noexcept override {
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Submitted(this, fence, value);
#endif
    if (direct_) direct_->Submitted(fence, value);
    timer_.Submitted(fence, value);
    submitted_ = fence && value && value != UINT64_MAX;
    if (!submitted_) {
      latest_.state = State::FAILED;
      latest_.reason = "hdr_submit_failed";
      Publish();
    }
  }

  void Presented(HRESULT result) noexcept override {
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Presented(this, result);
#endif
    if (result == DXGI_ERROR_WAS_STILL_DRAWING || !std::exchange(submitted_, false)) return;
    timer_.Presented(result == S_OK);
    if (result == S_OK) {
      accepted_generation_ = generation_;
      ++latest_.accepted;
    } else if (FAILED(result)) {
      latest_.state = State::FAILED;
      latest_.reason = "hdr_present_failed";
    } else {
      return;
    }
    Publish();
  }

  void RetireBuffers() noexcept override {
    if (transport_only_ && std::exchange(observing_effects_, false)) {
      hdr::external::attached_outputs.fetch_sub(1, std::memory_order_relaxed);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Retire(this);
#endif
    brightness_.Invalidate();
    pass_.RetireBuffers();
    truehdr_input_pass_.RetireBuffers();
    truehdr_input_.Reset();
    truehdr_input_bytes_ = 0;
    neural_output_.Reset();
    neural_bytes_ = 0;
    timer_ = {};
    submitted_ = false;
    ++generation_;
    latest_.gpu_ms = -1.f;
    latest_.accepted = 0;
    latest_.input_encoding = latest_.input_format = 0;
    latest_.input_color_space = UINT32_MAX;
    latest_.input_sdr_transfer = 0;
    latest_.internal_encoding = latest_.internal_format = 0;
    latest_.state = State::NOT_ATTACHED;
    latest_.reason = "not_attached";
    auto& status = hdr::published;
    std::unique_lock lock(status.mutex);
    if (status.owner == this) {
      status.latest = {};
      if (transport_only_) status.owner = nullptr;
    }
  }

 private:
  // A copy-compatible swapchain keeps a dormant converter for ResizeBuffers.
  // Only an active conversion should enable the external effect observer.
  void ObserveEffects() const noexcept {
    if (!std::exchange(observing_effects_, true)) {
      hdr::external::attached_outputs.fetch_add(1, std::memory_order_relaxed);
    }
  }

  void Publish() noexcept {
    auto& published = hdr::published;
    {
      std::unique_lock lock(published.mutex);
      published.owner = this;
      published.unwrapped_source = 0;
      published.unwrapped_generation = 0;
      published.latest = latest_;
    }
    if (logged_generation_ == generation_ && logged_state_ == latest_.state) return;
    logged_generation_ = generation_;
    logged_state_ = latest_.state;
    GuardHook([&] {
      std::ostringstream message;
      message << (transport_only_ ? "FG color transport " : "SDR to HDR ")
              << (api_ == sr::Api::DX12 ? "DX12" : api_ == sr::Api::DX11 ? "DX11" : "Vulkan")
              << ' ' << latest_.width << 'x' << latest_.height << " format=" << static_cast<DXGI_FORMAT>(latest_.output_format)
              << " space=" << TargetFor(static_cast<hdr::Encoding>(latest_.output)).color_space << " mode=" << latest_.shader_mode
              << " peak=" << latest_.peak_nits << " peak_source=" << static_cast<unsigned>(latest_.peak_source)
              << " display=" << latest_.display.monitor << " display_peak=" << latest_.display.peak_nits
              << " display_fullscreen=" << latest_.display.fullscreen_nits << " display_minimum=" << latest_.display.minimum_nits
              << " display_sdr_white=" << latest_.display.sdr_white_nits << " display_hdr=" << latest_.display.hdr_active
              << " display_advanced_profile_scope=" << static_cast<unsigned>(latest_.display.advanced_profile)
              << " white=" << latest_.paper_white_nits
              << " result=" << latest_.reason << " accepted=" << latest_.accepted
              << " sdk=0x" << std::hex << latest_.sdk_result << " d3d12_hresult=0x"
              << static_cast<uint32_t>(latest_.d3d12_hresult) << std::dec;
      if (settings_.backend == Backend::TRUEHDR) {
        if (const auto identity = neural_.Identity()) {
          message << " runtime=" << identity.major << '.' << identity.minor << '.' << identity.patch;
        }
      }
      message << " internal_encoding=" << latest_.internal_encoding << " internal_format=" << latest_.internal_format
              << " input_encoding=" << latest_.input_encoding << " input_format=" << latest_.input_format
              << " input_space=" << latest_.input_color_space << " input_sdr_transfer=" << latest_.input_sdr_transfer;
      Log(reshade::log::level::info, message.str());
    });
  }

  std::atomic<ULONG> references_{1};
  ComPtr<ID3D12Device> device_;
  const sr::Api api_;
  const HdrTargetDx12 target_;
  const bool native_sl_transport_;
  const bool transport_only_;
  mutable bool observing_effects_ = false;
  const HWND window_;
  hdr::BrightnessProbe brightness_;
  hdr::Status latest_;
  hdr::Settings settings_{};
  hdr::PassDx12 pass_;
  hdr::HostGuiDomainDx12 gui_domain_;
  hdr::FrameTimer timer_;
  std::optional<video::DirectSubmission> direct_;
  std::shared_ptr<native_dlaa::SessionDx12> bridge_session_;
  hdr::truehdr::StreamDx12 neural_;
  ComPtr<ID3D12Resource> neural_output_;
  hdr::PassDx12 truehdr_input_pass_;
  ComPtr<ID3D12Resource> truehdr_input_;
  uint64_t neural_bytes_ = 0, truehdr_input_bytes_ = 0;
  uint64_t generation_ = 0, accepted_generation_ = 0, logged_generation_ = 0;
  State logged_state_ = State::NOT_ATTACHED;
  bool submitted_ = false;
};

inline HRESULT RecordHostGui(temporal_backend::HdrOutputDx12* owner,
                             const temporal_backend::HdrHostGuiFrameDx12* frame,
                             temporal_backend::HdrHostGuiResultDx12* result) noexcept {
  if (!owner || !frame || !result) return E_INVALIDARG;
  // Published only alongside the same addon-owned Output implementation.
  return static_cast<Output*>(owner)->RecordHostGui(*frame, result);
}

inline bool MayRetryLinear(hdr::OutputPolicy policy, Output* attempted, temporal_backend::WindowResult result) noexcept {
  return result == temporal_backend::WindowResult::HDR_FORMAT_UNSUPPORTED
      && policy == hdr::OutputPolicy::EITHER && attempted
      && attempted->Target().format == DXGI_FORMAT_R10G10B10A2_UNORM;
}

inline ComPtr<Output> MakeOutput(ID3D12CommandQueue* queue, sr::Api api, HWND window,
                                 DXGI_FORMAT application_format, DXGI_COLOR_SPACE_TYPE application_space,
                                 hdr::OutputPolicy policy, IDXGIOutput* restrict_output = nullptr,
                                 bool native_sl_transport = false, bool reserve_transport = false) noexcept {
  const auto native = NativeEncoding(application_format, application_space);
  const bool transport_only = !native_sl_transport && policy == hdr::OutputPolicy::PQ_REQUIRED
      && (native == hdr::Encoding::SCRGB || reserve_transport);
  if (!transport_only) {
    if (!hdr::Requested()) return {};
    if (native != hdr::Encoding::UNKNOWN) {
      Declined(native == hdr::Encoding::SCRGB ? hdr::State::PRESERVED : hdr::State::NATIVE,
               native == hdr::Encoding::SCRGB ? "native_game_color_unconfirmed" : "hdr_input");
      return {};
    }
    if (application_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
        || application_format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
      Declined(hdr::State::NOT_ATTACHED, "native_game_color_unconfirmed");
      return {};
    }
    // The D3D11 bridge resolves multisampling and exposes encoded bytes
    // through a UNORM view. Do not decode an sRGB resource twice.
    const bool resolved_srgb = api == sr::Api::DX11 && (application_format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
                                                       || application_format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    if (!resolved_srgb && !EncodedSdr(application_format, application_space)) {
      Declined(hdr::State::FAILED, "unsupported_source_format");
      return {};
    }
  }
  ComPtr<ID3D12Device> device;
  if (!window || !queue || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
      || FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) return {};

  hdr::DisplayBrightness display;
  // An existing linear HDR source only requires the actual physical chain
  // to support the negotiated PQ signal. The frontend checks it after create.
  if (!transport_only) {
    ComPtr<IDXGIFactory1> display_factory;
    CreateDXGIFactory1(IID_PPV_ARGS(&display_factory));
    const auto initial = hdr::InitialDisplayDescription(hdr::DescribeWindowOutput(window, display_factory.Get()),
                                                        hdr::DescribeDisplayOutput(restrict_output));
    if (initial) display = hdr::QueryDisplayBrightness(*initial);
    if (!display.hdr_active) {
      Declined(hdr::State::NO_HDR_DISPLAY, "windows_hdr_inactive");
      return {};
    }
  }
  try {
    if (!fg::PinRuntimeCallback()) return {};
    if (api == sr::Api::VULKAN && !HoldingRuntimeLock()) {
      NoteFirstDirectxInitialize();
      renodx::utils::directx::Initialize();
    }
    const bool pq = policy != hdr::OutputPolicy::SCRGB_REQUIRED
        && SupportsTarget(device.Get(), DXGI_FORMAT_R10G10B10A2_UNORM);
    const bool linear = policy != hdr::OutputPolicy::PQ_REQUIRED && !pq
        && SupportsTarget(device.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    const auto encoding = hdr::SelectOutputEncoding(policy, pq, linear);
    if (encoding == hdr::Encoding::UNKNOWN) {
      Declined(hdr::State::FAILED, "hdr_output_format_unsupported");
      return {};
    }
    ComPtr<Output> output;
    output.Attach(new Output(device.Get(), api, TargetFor(encoding), window, display, false, native_sl_transport, transport_only));
    if (reserve_transport && transport_only && native != hdr::Encoding::SCRGB) return output;
    if (SUCCEEDED(output->Initialize())) return output;
  } catch (...) {
    Declined(hdr::State::FAILED, "hdr_initialization_failed");
    return {};
  }
  Declined(hdr::State::FAILED, "hdr_pipeline_failed");
  return {};
}

}  // namespace hdr_output
