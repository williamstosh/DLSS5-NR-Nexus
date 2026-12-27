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
  return sr::video::CanUpscale(desc.Width, desc.Height, client.right - client.left, client.bottom - client.top);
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
  using Motion = temporal_backend::MotionSourceDx12;

  static bool SameObject(IUnknown* a, IUnknown* b) noexcept {
    return a && b && (a == b || renodx::utils::directx::SameNativeObject(a, b));
  }

  struct DepthRead {
    ID3D12GraphicsCommandList* list;
    ID3D12Resource* image = nullptr;

    ~DepthRead() {
      native_dlaa::internal::Transition(list, image, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                        D3D12_RESOURCE_STATE_COMMON);
    }
  };

 public:
  bool ReadingDepth() const noexcept { return depth_key_.sequence != 0; }

  Status Record(const temporal_backend::VideoFrameDx12& frame, ID3D12Device* device, ID3D12Resource* color,
                const Delivery* delivery, float interval_ms, bool reset, sr::video::Observation& observation) {
    if (!sr::video::CanUpscale(observation.input_width, observation.input_height,
                              observation.output_width, observation.output_height)) {
      return {.result = Result::UNSUPPORTED, .reason = "no_larger_client_area"};
    }
    if (!delivery || !delivery->guides.motion_ready || !delivery->guides.depth_ready
        || !delivery->guides.depth || !delivery->guides.motion || delivery->depth_binding == Depth::UNAVAILABLE) {
      return {.result = Result::BUSY, .reason = "current_guides_not_ready"};
    }
    const auto& guides = delivery->guides;
    observation.guide_width = guides.width;
    observation.guide_height = guides.height;
    switch (delivery->depth_binding) {
      case Depth::NATIVE: observation.sr_depth = "native"; break;
      case Depth::FIXED_PLANE: observation.sr_depth = "fixed_plane"; break;
      default: return {.result = Result::UNSUPPORTED, .reason = "depth_provenance_missing"};
    }
    const bool nvof = delivery->motion_source == Motion::NV_ESTIMATED;
    if (!nvof && delivery->motion_source != Motion::AMD_ESTIMATED) {
      return {.result = Result::UNSUPPORTED, .reason = "estimated_motion_required"};
    }
    observation.sr_motion = nvof ? "nvof" : "amd";
    const auto identity = bridge::ReadSourceIdentity();
    if (!identity || !identity->sequence || identity->redraw) {
      return {.result = Result::BUSY, .reason = "no_new_carrier_source"};
    }
    const auto hdr = frame.color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
        || frame.color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
        || frame.color_space == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
    const auto config = native_dlaa::PresentDx12::FeatureConfiguration(
        observation.input_width, observation.input_height, hdr, false,
        {observation.output_width, observation.output_height, observation.preset});
    if (output_ && (config != configuration_ || queue_ != frame.queue)) Retire();
    if (!output_) {
      if (!session_) {
        session_ = native_dlaa::SessionDx12::ForDevice(temporal_backend::client::NATIVE_DEVICE_IDENTITY(device));
        if (!session_) return {.result = Result::BUSY, .reason = "previous_device_retiring"};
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
      if (state.result != Result::READY) return state;
      state = output.preparation.Submit(frame.queue);
      if (state.result != Result::READY) return state;
    }
    auto** prepared = output.preparation.CompletedFeature();
    const bridge::DepthKey key{identity->generation, identity->sequence, identity->display_epoch};
    auto* depth = bridge::CurrentDepth(key);
    // A busy inference turn skips this recording, but does not cancel a
    // valid request for the next source frame or reset its depth history.
    const bool requested = depth && frame.buffer_generation && frame.application_attempt
        && (!output.prepare_needed || (prepared && *prepared))
        && guides.width == observation.input_width && guides.height == observation.input_height
        && depth->Request(*identity, frame.application, frame.application_color, frame.queue, device,
                          guides.width, guides.height, SameObject);
    const ngx_serial::PresentTurn turn(true, std::chrono::milliseconds::zero());
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    native_dlaa::ContextDx12* missing = nullptr;
    DepthRead depth_read{list};
    bridge::DepthHistory selected;
    std::optional<temporal_backend::OutputDx12> local_guides;
    if (requested && depth->image && runtime->Owns(depth->image) && depth->BeginRead()) {
      depth_key_ = key;
      selected = depth->history;
      // Only this SR invocation may substitute the depth view. NR and frame
      // generation retain the producer's original motion/depth pair.
      depth_read.image = depth->image;
      local_guides.emplace(guides).depth = depth->image;
      observation.sr_depth = "none";
      native_dlaa::internal::Transition(list, depth_read.image, D3D12_RESOURCE_STATE_COMMON,
                                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    const temporal_backend::FrameDx12 source{
        .commands = list, .color = color, .color_state = D3D12_RESOURCE_STATE_COMMON,
        .color_space = frame.color_space, .source_generation = guides.source_generation,
        .source_sequence = guides.source_sequence,
        .reset = reset || delivery->reset || display_epoch_ != identity->display_epoch || selected != depth_history_};
    const auto recorded = output.edit.Record(runtime, {
        .commands = list, .queue = frame.queue, .source = &source, .guides = local_guides ? &*local_guides : &guides,
        .shaders = {.prepare = {__temporal_native_dlaa_prepare.data(), __temporal_native_dlaa_prepare.size()},
                    .vertex = {__temporal_native_dlaa_vertex.data(), __temporal_native_dlaa_vertex.size()},
                    .pixel = {__temporal_native_dlaa_pixel.data(), __temporal_native_dlaa_pixel.size()}},
        .estimated_motion = nvof ? native_dlaa::EstimatedMotionDx12::NVOF : native_dlaa::EstimatedMotionDx12::AMD,
        .jitter = native_dlaa::FrameJitterDx12::EXPERIMENTAL_ZERO,
        .recording = ++serial_, .delta_ms = interval_ms,
        .prepared_feature = prepared ? prepared : &missing, .prepared_source_generation = source.source_generation,
        .upscale_target = target, .upscale_preset = observation.preset});
    if (output.preparation.AcknowledgeTransfer()) output.prepare_needed = false;
    if (recorded.status.reason && std::string_view(recorded.status.reason) == "feature_preparation_pending") {
      output.prepare_needed = true;
    }
    if (recorded.needs_resolution) pending_ = serial_;
    if (recorded.recorded_rgb) {
      observation.carrier = CarrierFrameFor(*identity);
      recorded_epoch_ = identity->display_epoch;
      recorded_depth_ = recorded.bound_depth == depth_read.image ? selected : bridge::DepthHistory{};
      recorded_motion_source_ = StandaloneMotionSource(*delivery);
      recorded_depth_source_ = depth_read.image ? scene_feed::Source::NONE : StandaloneDepthSource(*delivery);
    }
    return recorded.status;
  }

  bool Submitted(ID3D12Fence* fence, uint64_t value, sr::video::Observation& observation, SceneBase scene = {}) noexcept {
    const bool submitted = fence && value && value != UINT64_MAX;
    // Execute may already have consumed the list if the queue Signal failed.
    // Do not discard commands or return their resources to the allocator.
    Microsoft::WRL::ComPtr<ID3D12Fence> recovered;
    if (pending_ && !fence && value == UINT64_MAX && SUCCEEDED(output_->device->CreateFence(
            0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&recovered))) && SUCCEEDED(queue_->Signal(recovered.Get(), 1))) {
      fence = recovered.Get();
      value = 1;
    }
    // The state transitions alone require a receipt, including a BUSY
    // return before the SDK accepted this recording.
    bool resolved = true;
    if (ReadingDepth()) {
      auto* depth = bridge::CurrentDepth(std::exchange(depth_key_, {}));
      resolved = depth && depth->Resolve(fence, value, SameObject);
    }
    if (!resolved) observation.carrier = {};
    if (!pending_) return true;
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
      if (submitted && resolved && observation.state == sr::video::State::ACTIVE) {
        if (history.resource_generation) {
          observation.sr_depth = history.before_clear ? "bridge_before_clear" : "bridge_native";
        }
        scene.Record(fence, value, scene_feed::Consumer::SR, motion,
                     history.resource_generation ? scene_feed::Source::DISCOVERED : depth_source,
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
  bridge::DepthKey depth_key_;
  bridge::DepthHistory depth_history_, recorded_depth_;
  scene_feed::Source recorded_motion_source_ = scene_feed::Source::NONE;
  scene_feed::Source recorded_depth_source_ = scene_feed::Source::NONE;
  uint64_t serial_ = 0, pending_ = 0, display_epoch_ = 0, recorded_epoch_ = 0;
};

}  // namespace video
