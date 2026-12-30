/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included inside dlssnr.hpp's internal namespace. The Carrier owns the
// presentation list, not an engine SR dispatch or a game NGX binding.
namespace video {

inline bool CanAttachPresentSr(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc) noexcept {
  const auto identity = bridge::ReadSourceIdentity();
  RECT client{};
  if (!identity || identity->output_window != reinterpret_cast<uintptr_t>(window)
      || !GetClientRect(window, &client) || client.right <= client.left || client.bottom <= client.top) return false;
  return sr::video::CanPresentSr(desc.Width, desc.Height, client.right - client.left, client.bottom - client.top,
                                 sr::AllowPresentDlaa());
}

inline sr::video::CarrierFrame CarrierFrameFor(const bridge::SourceIdentity& source) noexcept {
  if (!source.visible || source.redraw) return {};
  return {source.output_window, source.generation, source.display_epoch, source.sequence};
}

inline scene_feed::SrSize ConfirmedCarrierSize(const sr::video::Observation& status,
                                               const sr::video::CarrierFrame& current, int64_t now) noexcept {
  if (!status.CurrentCarrier(current, now, scene_feed::MAX_AGE_NS)) return {};
  return {status.input_width, status.input_height, status.output_width, status.output_height};
}

inline scene_feed::SrSize ConfirmedCarrierSize(const sr::video::Observation& status) noexcept {
  const auto source = bridge::ReadSourceIdentity();
  if (!source) return {};
  return ConfirmedCarrierSize(status, CarrierFrameFor(*source), SteadyNowNs());
}

class PresentSr {
  using Output = native_dlaa::StreamDx12::Output;
  using Status = native_dlaa::Status;
  using Result = native_dlaa::Result;
  using Delivery = temporal_backend::client::Delivery;
  using Depth = temporal_backend::client::DepthBindingDx12;

 public:
  static bool BindGuides(const Delivery* delivery, sr::video::Observation& observation,
                         native_dlaa::PresentInputDx12& input) noexcept {
    using scene_feed::Source;
    if (!delivery || delivery->guides.result != temporal_backend::Result::READY
        || !delivery->guides.motion_ready || !delivery->guides.depth_ready
        || !delivery->guides.motion || !delivery->guides.depth
        || delivery->depth_binding == Depth::UNAVAILABLE) return false;
    const auto selected = scene_feed::Select(scene_feed::Consumer::SR, StandaloneMotionSource(*delivery),
                                             StandaloneDepthSource(*delivery), PreferEstimatedMotion());
    if (!selected.usable) return false;
    const auto& guides = delivery->guides;
    observation.guide_width = guides.width;
    observation.guide_height = guides.height;
    observation.sr_motion = selected.motion == Source::GAME ? "native" : scene_feed::Name(selected.motion);
    observation.sr_depth = selected.depth == Source::GAME ? "native"
        : selected.depth == Source::PLANE ? "fixed_plane" : scene_feed::Name(selected.depth);
    // Motion is already normalized and unjittered. The color phase is in
    // source pixels, independent of both the guide grid and output scale.
    const auto phase = delivery->raster_jitter_uv ? delivery->raster_jitter_uv
        : delivery->depth_binding == Depth::NATIVE ? delivery->depth_jitter_uv : std::nullopt;
    observation.measured_jitter = phase.has_value();
    input.guides = &guides;
    input.motion_source = delivery->motion_source;
    input.jitter = observation.measured_jitter ? native_dlaa::FrameJitterDx12::MEASURED
                                              : native_dlaa::FrameJitterDx12::EXPERIMENTAL_ZERO;
    input.jitter_x = observation.measured_jitter ? (*phase)[0] * observation.input_width : 0.f;
    input.jitter_y = observation.measured_jitter ? (*phase)[1] * observation.input_height : 0.f;
    return true;
  }

  Status Record(const temporal_backend::VideoFrameDx12& frame, ID3D12Device* device, ID3D12Resource* color,
                const Delivery* delivery, float interval_ms, bool reset, sr::video::Observation& observation,
                scene_layers::SrTurn* layers = nullptr, bool native_scene = false, SceneBase scene = {}) {
    if (!sr::video::CanPresentSr(observation.input_width, observation.input_height,
                                observation.output_width, observation.output_height, sr::AllowPresentDlaa())) {
      return {.result = Result::UNSUPPORTED, .reason = "no_larger_client_area"};
    }
    uint32_t original_width = 0, original_height = 0;
    if (native_scene) {
      Microsoft::WRL::ComPtr<ID3D11Texture2D> application;
      if (!scene.output || !scene.sequence || !frame.application_color
          || FAILED(frame.application_color->QueryInterface(IID_PPV_ARGS(&application)))) {
        return {.result = Result::BUSY, .reason = "current_scene_source_unavailable"};
      }
      if (scene.game_sr) return {.result = Result::REPEATED, .reason = "upstream_sr"};
      D3D11_TEXTURE2D_DESC original{};
      application->GetDesc(&original);
      original_width = original.Width;
      original_height = original.Height;
    } else {
      Microsoft::WRL::ComPtr<ID3D12Resource> application;
      if (!frame.application_color || FAILED(frame.application_color->QueryInterface(IID_PPV_ARGS(&application)))) {
        return {.result = Result::UNSUPPORTED, .reason = "carrier_source_unavailable"};
      }
      const auto original = application->GetDesc();
      original_width = static_cast<uint32_t>(original.Width);
      original_height = original.Height;
    }
    if (original_width != observation.input_width || original_height != observation.input_height) {
      return {.result = Result::UNSUPPORTED, .reason = "application_source_extent_mismatch"};
    }
    native_dlaa::PresentInputDx12 input;
    if (!BindGuides(delivery, observation, input)) {
      return {.result = Result::BUSY, .reason = "current_guides_not_ready"};
    }
    const auto& guides = *input.guides;
    const auto identity = native_scene ? decltype(bridge::ReadSourceIdentity()){} : bridge::ReadSourceIdentity();
    if (!native_scene && (!identity || !identity->sequence || identity->redraw)) {
      return {.result = Result::BUSY, .reason = "no_new_carrier_source"};
    }
    const uint64_t source_epoch = native_scene ? guides.source_generation : identity->display_epoch;
    const auto hdr = frame.color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
        || frame.color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
        || frame.color_space == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
    const auto config = native_dlaa::PresentDx12::FeatureConfiguration(
        observation.input_width, observation.input_height, hdr, false,
        native_dlaa::PresentDx12::OutputTarget(observation.input_width, observation.input_height,
            observation.output_width, observation.output_height, observation.preset));
    if (output_ && (config != configuration_ || queue_ != frame.queue)) Retire();
    if (!output_) {
      if (!session_) {
        session_ = native_dlaa::SessionDx12::ForDevice(temporal_backend::client::NATIVE_DEVICE_IDENTITY(device));
        if (!session_) {
          observation.preparing_sr = true;
          return {.result = Result::BUSY, .reason = "previous_device_retiring"};
        }
      }
      output_ = std::shared_ptr<Output>(new Output{
          .session = session_, .device = device,
          .report_release_failure = +[](const Status& failure) noexcept {
            GuardHook([&] { Log(reshade::log::level::warning, std::string("Present DLSS SR: ") + failure.reason); });
          }}, Output::Retire);
      configuration_ = config;
      queue_ = frame.queue;
    }
    auto& output = *output_;
    Status state{.result = Result::BUSY, .reason = "official_sr_preparing"};
    auto* runtime = output.session->Read(&state);
    if (!runtime) {
      if (!output.session->Started() && state.result == Result::BUSY) {
        sr::video::StartSessionDx12(output.session.get(), device, AddonDirectory(), sr::Api::DX12);
      }
      // Preserve the existing retry on the next resize for failed startup.
      // The current output still owns the failed session until it retires.
      if (state.result != Result::BUSY) session_.reset();
      observation.preparing_sr = state.result == Result::BUSY;
      return state;
    }
    auto* list = frame.commands;
    auto* target = frame.output;
    if (runtime->device.Get() != device) {
      if (!renodx::utils::directx::NativeFromReShadeProxy(&list) || !runtime->CanRecord(list)) {
        return {.result = Result::UNSUPPORTED, .reason = "sr_command_device_mismatch"};
      }
      renodx::utils::directx::NativeFromReShadeProxy(&color);
      renodx::utils::directx::NativeFromReShadeProxy(&target);
    }
    if (output.prepare_needed) {
      state = output.preparation.Start(runtime, config, frame.queue, output.session);
      if (state.result != Result::READY) {
        observation.preparing_sr = state.result == Result::BUSY;
        return state;
      }
      state = output.preparation.Submit(frame.queue);
      if (state.result != Result::READY) {
        observation.preparing_sr = state.result == Result::BUSY;
        return state;
      }
    }
    auto** prepared = output.preparation.CompletedFeature();
    const ngx_serial::PresentTurn turn(true, std::chrono::milliseconds::zero());
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    native_dlaa::ContextDx12* missing = nullptr;
    const auto& selected = delivery->carrier_depth;
    const auto motion_source = StandaloneMotionSource(*delivery);
    const auto depth_source = StandaloneDepthSource(*delivery);
    Raster raster{};
    if (scene_feed::Enabled() && identity) {
      bridge::SceneDelivery* scene = nullptr;
      const bridge::DepthKey key{identity->generation, identity->sequence, identity->display_epoch};
      bridge::CurrentDepth(key, &scene);
      const auto phase = scene ? bridge::ResolveCarrierPhase(scene->fields, bridge::CurrentSceneFacts(key)) : bridge::CarrierPhase{};
      if (phase.known && (phase.shifted || !observation.measured_jitter)) {
        observation.measured_jitter = true;
        input.jitter = native_dlaa::FrameJitterDx12::MEASURED;
        input.jitter_x = scene->fields.jitter_u * observation.input_width;
        input.jitter_y = scene->fields.jitter_v * observation.input_height;
      }
      if (phase.shifted) {
        raster = {guides.source_generation, guides.source_sequence, {scene->fields.jitter_u, scene->fields.jitter_v}};
        input.viewport_shifted = true;
        // Camera gather reads raw raster flow. Only the local SR preparation
        // converts it to the game's unjittered UV convention. A supplied M
        // (including reconstruction) already follows that convention.
        if (!reset && !delivery->reset && delivery->motion_source != temporal_backend::MotionSourceDx12::NATIVE
            && raster_history_.generation == raster.generation && raster_history_.sequence + 1 == raster.sequence) {
          input.raster_delta = {raster.uv[0] - raster_history_.uv[0], raster.uv[1] - raster_history_.uv[1]};
        }
      }
    }
    const temporal_backend::FrameDx12 source{
        .commands = list, .color = color, .color_state = D3D12_RESOURCE_STATE_COMMON,
        .color_space = frame.color_space, .source_generation = guides.source_generation,
        .source_sequence = guides.source_sequence,
        .reset = reset || delivery->reset || display_epoch_ != source_epoch || selected != depth_history_
            || motion_source != motion_history_ || depth_source != depth_source_history_
            || bool(raster.sequence) != bool(raster_history_.sequence)};
    input.commands = list;
    input.queue = frame.queue;
    input.source = &source;
    input.shaders = {.prepare = {__temporal_native_dlaa_prepare.data(), __temporal_native_dlaa_prepare.size()},
                     .vertex = {__temporal_native_dlaa_vertex.data(), __temporal_native_dlaa_vertex.size()},
                     .pixel = {__temporal_native_dlaa_pixel.data(), __temporal_native_dlaa_pixel.size()}};
    input.recording = ++serial_;
    input.delta_ms = interval_ms;
    input.prepared_feature = prepared ? prepared : &missing;
    input.prepared_source_generation = source.source_generation;
    input.upscale_target = target;
    input.upscale_preset = observation.preset;
    if (layers) input.layer = layers->Input(observation.before != 0);
    const auto recorded = output.edit.Record(runtime, input);
    if (layers) layers->exported = recorded.exported_layer;
    if (output.preparation.AcknowledgeTransfer()) output.prepare_needed = false;
    if (recorded.status.reason && std::string_view(recorded.status.reason) == "feature_preparation_pending") {
      output.prepare_needed = true;
      observation.preparing_sr = recorded.status.result == Result::BUSY;
    }
    if (recorded.needs_resolution) pending_ = serial_;
    if (recorded.recorded_rgb) {
      observation.restored_ui = recorded.restored_ui;
      if (identity) observation.carrier = CarrierFrameFor(*identity);
      recorded_epoch_ = source_epoch;
      recorded_depth_ = selected;
      recorded_raster_ = raster;
      recorded_motion_source_ = motion_source;
      recorded_depth_source_ = depth_source;
    }
    return recorded.status;
  }

  bool Submitted(ID3D12Fence* fence, uint64_t value, sr::video::Observation& observation, SceneBase scene = {}) noexcept {
    if (!pending_) return true;
    const bool submitted = fence && value && value != UINT64_MAX;
    // Execute may already have consumed the list if the queue Signal failed.
    // Do not discard commands or return their resources to the allocator.
    Microsoft::WRL::ComPtr<ID3D12Fence> recovered;
    if (!fence && value == UINT64_MAX && SUCCEEDED(output_->device->CreateFence(
            0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&recovered))) && SUCCEEDED(queue_->Signal(recovered.Get(), 1))) {
      fence = recovered.Get();
      value = 1;
    }
    const auto epoch = std::exchange(recorded_epoch_, 0);
    const auto history = std::exchange(recorded_depth_, {});
    const auto motion = std::exchange(recorded_motion_source_, scene_feed::Source::NONE);
    const auto depth_source = std::exchange(recorded_depth_source_, scene_feed::Source::NONE);
    if (!fence && !value) {
      output_->discarded_recording = std::exchange(pending_, 0);
      output_.reset();
      return false;
    }
    const auto current = std::exchange(pending_, 0);
    if (!fence || value == UINT64_MAX || !output_->edit.Commit(current, fence, value)) {
      output_->unproven_submission = true;
      output_.reset();
      return false;
    }
    if (epoch) {
      display_epoch_ = epoch;
      depth_history_ = history;
      raster_history_ = recorded_raster_;
      motion_history_ = motion;
      depth_source_history_ = depth_source;
      if (submitted && observation.state == sr::video::State::ACTIVE) {
        if (history.resource_generation) {
          observation.sr_depth = history.before_clear ? "bridge_before_clear" : "bridge_native";
        }
        scene.Record(fence, value, scene_feed::Consumer::SR, motion, depth_source,
                     {observation.input_width, observation.input_height, observation.output_width, observation.output_height});
      }
    }
    return true;
  }

  // Resize retires the feature, descriptors and history. The frontend
  // retains its device, so keep the NGX lease across the gap before the
  // next guide pair arrives. An in-flight old output owns its own lease.
  void Retire() noexcept {
    output_.reset();
    queue_ = nullptr;
    display_epoch_ = 0;
    depth_history_ = {};
    raster_history_ = {};
    motion_history_ = depth_source_history_ = scene_feed::Source::NONE;
  }

  void Disable() noexcept {
    Retire();
    session_.reset();
  }

 private:
  std::shared_ptr<native_dlaa::SessionDx12> session_;
  std::shared_ptr<Output> output_;
  native_dlaa::ConfigurationDx12 configuration_;
  ID3D12CommandQueue* queue_ = nullptr;  // Borrowed from the serializing frontend.
  struct Raster {
    uint64_t generation = 0, sequence = 0;
    std::array<float, 2> uv{};
  };
  Raster raster_history_, recorded_raster_;
  bridge::DepthHistory depth_history_, recorded_depth_;
  scene_feed::Source motion_history_ = scene_feed::Source::NONE, depth_source_history_ = scene_feed::Source::NONE;
  scene_feed::Source recorded_motion_source_ = scene_feed::Source::NONE;
  scene_feed::Source recorded_depth_source_ = scene_feed::Source::NONE;
  uint64_t serial_ = 0, pending_ = 0, display_epoch_ = 0, recorded_epoch_ = 0;
};

}  // namespace video
