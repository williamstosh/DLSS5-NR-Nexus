/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in dlssnr.hpp's internal namespace after the Present recorder.
inline scene_feed::Source StandaloneMotionSource(const temporal_backend::client::Delivery& delivery);
inline scene_feed::Source StandaloneDepthSource(const temporal_backend::client::Delivery& delivery);

namespace video {

inline bool UsesGuides(IDXGISwapChain* frontend) {
  const bool scene = SceneSrAttached(frontend);
  return CarrierSrRequested() || OwnsNr(scene) || (scene && SceneSrActive());
}

inline bool UsesGuides() {
  return UsesGuides(nullptr);
}

// The video frontend's buffer generation and attempt are different clocks
// from the application base observed by Scene Feed.
struct SceneBase {
  output_framerate::OutputIdentity output;
  uint64_t sequence = 0;
  uint64_t ordinary_depth_attempt = 0;
  bool game_sr = false;

  static SceneBase Current(const PresentStream& stream) {
    const auto& current = stream.temporal_source.pair.current;
    if (!stream.temporal_source_new || stream.temporal_source_pending || stream.temporal_media_source.associated
        || current.output != stream.application_output || current.source.sequence != stream.application_sequence
        || current.content != temporal_guides::Content::APPLICATION) return {};
    return {.output = stream.application_output, .sequence = stream.application_sequence,
            .game_sr = stream.present_sr == PresentSrChoice::GAME_SR || stream.dx11_sr_delivered};
  }

  void Record(ID3D12Fence* fence, uint64_t value, scene_feed::Consumer consumer,
              scene_feed::Source motion, scene_feed::Source depth, scene_feed::SrSize size = {}) const {
    if (!output || !sequence || !fence || !value || value == UINT64_MAX
        || (motion == scene_feed::Source::NONE && depth == scene_feed::Source::NONE)
        || !output_framerate::IsCurrentOutput(output)) return;
    scene_feed::Record(output, output.generation, sequence, consumer, motion, depth, size);
    if (!ordinary_depth_attempt || depth != scene_feed::Source::DISCOVERED) return;
    // Renew only after the video NR/SR consumer reports this borrowed D.
    std::optional<RuntimeLock> lock;
    if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
    const auto found = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
    if (found == present_streams.end()) return;
    auto& stream = found->second;
    if (stream.application_output == output && stream.application_sequence == sequence
        && stream.ordinary_depth_owner && stream.standalone_source.application_attempt == ordinary_depth_attempt) {
      stream.ordinary_depth_delivered = true;
    }
  }
};

// The pre-effects reader and the later video copy have different colour
// resources. Their common identity is the frontend's application attempt.
class D3DGuides {
  using Delivery = temporal_backend::client::Delivery;
  using Submission = temporal_backend::client::GuideSubmission;

 public:
  const Delivery* Acquire(const temporal_backend::VideoFrameDx12& frame, bool after_video,
                          ID3D12Device* layer_device = nullptr) noexcept {
    if (reader_ || !UsesGuides(frame.application) || !frame.application || !frame.application_color
        || !frame.input || !frame.queue || HoldingRuntimeLock()) return nullptr;
    const auto frontend = reinterpret_cast<uintptr_t>(frame.application);
    const auto application_color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(frame.application_color));
    GuardHook([&] {
      RuntimeLock lock(runtime_mutex);
      const auto entry = std::ranges::find_if(present_streams, [&](const auto& item) {
        const auto& stream = item.second;
        const auto& source = stream.VideoSource();
        return source.Matches(frontend, application_color, frame.buffer_generation, frame.application_attempt,
                              stream.temporal_epoch, stream.temporal_source.pair.current.source.sequence);
      });
      if (entry == present_streams.end()) return;
      auto& stream = entry->second;
      const auto& source = stream.VideoSource();
      auto& delivery = stream.standalone_guides;
      auto& producer = stream.standalone_submission;
      if (!stream.temporal_source_new || stream.temporal_source_pending || stream.temporal_media_source.associated
          || !output_framerate::IsCurrentOutput(stream.application_output)) return;
      const auto& early = stream.standalone_dx11_early;
      const bool bridged = early.source_epoch == source.source_epoch && early.source_sequence == source.source_sequence;
      if (bridged && (early.application_color != source.application_color || early.buffer_generation != frame.buffer_generation
                      || early.application_attempt != frame.application_attempt || early.color_space != frame.color_space)) return;
      scene_ = SceneBase::Current(stream);
      const InjectedCommandScope injected;
      // The application layer is independent of the M/D reader. It can
      // still accompany an unscaled base while guides or SR are warming up.
      const auto image = frame.input->GetDesc();
      if (layer_device && !layers_.before.sequence) {
        layers_.Begin(stream, layer_device, frame.queue, image, frame.output->GetDesc());
      }
      if (producer.Staged(frame.queue, bridged ? early.color : frame.application_color,
                          source.source_epoch, source.source_sequence,
                          bridged ? early.producer_fence : nullptr, bridged ? early.producer_value : 0)) {
        // Only the post-VSR group may overtake the optical-flow wait.
        if (after_video && frame.prefix && FAILED(frame.prefix->Submit(frame.queue, frame.commands))) {
          producer.CancelStaged();
          return;
        }
        if (!producer.SubmitStaged(&delivery)) return;
      }
      if (!delivery.HasGuides(source.source_epoch, source.source_sequence) || !delivery.context
          || (!delivery.guides.motion_ready && !delivery.guides.depth_ready)) return;
      if (delivery.context->width != image.Width || delivery.context->height != image.Height) return;
      const auto completed = delivery.fence->GetCompletedValue();
      if (completed == UINT64_MAX) return;
      if (producer.queue.Get() != frame.queue) {
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        if (FAILED(frame.queue->GetDevice(IID_PPV_ARGS(&device)))
            || !renodx::utils::directx::SameNativeObject(device.Get(), producer.device.Get())
            || (completed < delivery.value && FAILED(frame.queue->Wait(delivery.fence.Get(), delivery.value)))) return;
      }
      reader_ = producer.ReserveReader(delivery);
      if (reader_) {
        delivery_ = delivery;
        if (stream.ordinary_depth_owner && delivery.discovered_depth && !delivery.discovered_sr_depth && delivery.SuppliedDepth()) {
          scene_.ordinary_depth_attempt = stream.standalone_source.application_attempt;
        }
        if (delivery.HasNativeMotion() && PreferEstimatedMotion()) {
          estimated_motion_ = producer.EstimatedMotion(delivery);
        }
        interval_ms_ = stream.application_interval_ms;
        queue_ = frame.queue;
      }
    });
    if (!reader_) return nullptr;
    return estimated_motion_ && PreferEstimatedMotion() ? &*estimated_motion_ : &delivery_;
  }

  float IntervalMs() const noexcept { return interval_ms_; }
  scene_layers::SrTurn& Layers() noexcept { return layers_; }
  void DeliverLayers(const SceneBase& scene, ID3D12Fence* fence, uint64_t value) noexcept {
    auto turn = std::exchange(layers_, {});
    if (!turn.exported || !scene.output || !fence || !value || value == UINT64_MAX) return;
    std::optional<RuntimeLock> lock;
    if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
    const auto found = present_streams.find(reinterpret_cast<const void*>(scene.output.swapchain));
    if (found != present_streams.end() && found->second.application_output == scene.output
        && found->second.application_sequence == scene.sequence) turn.Deliver(found->second, fence, value);
  }
  SceneBase Scene() const noexcept { return scene_; }

  void Submitted(ID3D12Fence* fence, uint64_t value) noexcept {
    scene_ = {};
    if (!reader_) return;
    // A failed Execute tail still owns the reader. Both D3D frontends keep
    // their creation queue across resizes, so a later successful video
    // Signal covers this read too. A discarded list cannot prove that.
    if (awaiting_queue_tail_ && (!fence || !value || value == UINT64_MAX)) return;
    Microsoft::WRL::ComPtr<ID3D12Fence> recovery;
    if (!fence && value == UINT64_MAX) {
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      if (SUCCEEDED(queue_->GetDevice(IID_PPV_ARGS(&device)))
          && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&recovery)))
          && SUCCEEDED(queue_->Signal(recovery.Get(), 1))) {
        fence = recovery.Get();
        value = 1;
      }
    }
    delivery_ = {};
    estimated_motion_.reset();
    queue_ = nullptr;
    awaiting_queue_tail_ = !fence && value == UINT64_MAX;
    if (awaiting_queue_tail_) return;
    reader_->Submitted(fence, value);
    reader_.reset();
  }

 private:
  std::shared_ptr<Submission::Reader> reader_;
  Delivery delivery_;
  std::optional<Delivery> estimated_motion_;
  SceneBase scene_;
  scene_layers::SrTurn layers_;
  ID3D12CommandQueue* queue_ = nullptr;  // Borrowed through Submitted.
  float interval_ms_ = 0.f;
  bool awaiting_queue_tail_ = false;
};

// The filter's private RT and buffer generation are not a display identity.
// Bind only to the application Present which supplied this exact base.
struct MonitorColor {
  fg::xefg::OrdinaryPresentAttempt attempt;
  output_framerate::OutputIdentity output;
  uint64_t reset_epoch = 0;
  uint64_t scene_sequence = 0;
  MonitorDelivery receipt;
  temporal_backend::AmdAnalysisUse amd_analysis;

  // Caller holds runtime_mutex. An aliased backbuffer cannot select an owner.
  static MonitorColor Match(uintptr_t frontend, uintptr_t backbuffer, uint64_t configuration) {
    if (!frontend || !backbuffer) return {};
    MonitorColor result;
    for (const auto& [key, owner] : ordinary_present_attempts) {
      if (owner.backbuffer != backbuffer) continue;
      if (result.attempt || owner.swapchain != frontend || !owner.attempt
          || owner.attempt != CurrentOrdinaryPresentAttempt(key) || !owner.pre_effects_full_color
          || owner.monitor_configuration != configuration || owner.producer_conflict
          || !owner.output || owner.output.view != 0 || owner.output.swapchain != owner.attempt.owner
          || !output_framerate::IsCurrentOutput(owner.output)) return {};
      const auto stream = present_streams.find(key);
      if (stream == present_streams.end() || stream->second.application_output != owner.output) return {};
      result = {.attempt = owner.attempt, .output = owner.output, .reset_epoch = history_reset_epoch.load(),
                .scene_sequence = SceneBase::Current(stream->second).sequence};
    }
    return result;
  }

  void Submitted(const PresentNrColorWrite& written) {
    if (!attempt) return;
    const auto owner = ordinary_present_attempts.find(reinterpret_cast<const void*>(attempt.owner));
    if (owner == ordinary_present_attempts.end() || owner->second.attempt != attempt
        || owner->second.output != output || owner->second.producer_conflict) return;
    receipt = MakeOrdinaryMonitorColor(owner->second, written, reset_epoch);
  }

  void Presented(HRESULT result, const std::shared_ptr<PresentStream::VideoCompletion>& split = {}) noexcept {
    // A busy retry keeps this exact image beyond the ReShade Present event.
    // The FG owner counts physical and generated presentations separately.
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
    const auto pending = std::exchange(receipt, {});
    if (result != S_OK || pending.consumer == MonitorConsumer::NONE) return;
    std::optional<RuntimeLock> lock;
    if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
    const auto stream = present_streams.find(reinterpret_cast<const void*>(pending.output.swapchain));
    if (stream == present_streams.end() || stream->second.application_output != pending.output) return;
    if (!AcceptOrdinaryMonitorColor(stream->second, pending, amd_analysis)) return;
    if (split && split->recording && split->colors[1] && split->attempt == pending.frame.sequence
        && split->output == pending.output && split->reset_epoch == pending.reset_epoch
        && split->count == pending.frame.pass_count && split->pending.identity.configuration_generation == pending.configuration) {
      split->accepted = true;
      stream->second.video_completion = split;
    }
  }
};

// Carrier receives the game's completed base, not a game Before-SR redirect.
// Its owned video callback supplies a separate application frame identity.
struct CarrierLiteTurn {
  const IDXGISwapChain4* application = nullptr;
  temporal_backend::ApplicationFrameIdentityDxgi consumed;

  bool Take(const temporal_backend::VideoFrameDx12& frame) noexcept {
    if (!frame.application || !frame.application_color || !frame.buffer_generation || !frame.application_attempt) return false;
    const temporal_backend::ApplicationFrameIdentityDxgi current{.buffer_generation = frame.buffer_generation,
                                                                 .application_attempt = frame.application_attempt};
    if (application == frame.application && consumed == current) return false;
    application = frame.application;
    consumed = current;
    return true;
  }
};
// One independent output owns both sides of the filter. The frontend owns
// the list, its slot colours and the queue, and serializes Record/Submitted.
class NrStages {
  using Delivery = temporal_backend::client::Delivery;
  using Motion = temporal_backend::MotionSourceDx12;
  using Frame = temporal_backend::VideoFrameDx12;

  struct Stage {
    PresentStream stream;
    present_frame_policy::Frame source;
    NrRecording recording;
    uint32_t input_passes = 0;
    uint32_t video_signature = 0;
    bool recorded = false;

    void Retire() {
      const auto* handle = stream.Handle();
      if (const auto it = features.find(handle); it != features.end()) {
        ReleaseAdaptiveCache(&it->second, true);
        ReleaseAllNrSlots(it->second, true);
        ReleaseCom(it->second.norm.commit);
        features.erase(it);
      }
      RetireWorkset({handle, reinterpret_cast<const ID3D12Resource*>(&stream)});
      source = {};
    }
  };

 public:
  NrStages() = default;
  NrStages(const NrStages&) = delete;
  NrStages& operator=(const NrStages&) = delete;
  ~NrStages() { Reset(); }

  // Called by the frontend between submissions, including on an in-place
  // switch back to ordinary Present. No further video callback is required.
  void Reset() noexcept {
    monitor_ = {};
    split_.reset();
    if (!before_ && !after_ && !fixed_.motion && !fixed_.depth && !fixed_.upload) return;
    std::optional<RuntimeLock> lock;
    if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
    if (before_) before_->Retire();
    if (after_) after_->Retire();
    before_.reset();
    after_.reset();
    RetirePresentResource(&fixed_.motion);
    RetirePresentResource(&fixed_.depth);
    RetirePresentResource(&fixed_.upload);
    fixed_ = {};
    fixed_recorded_ = false;
  }

  // The caller has matched the guide delivery to this application image,
  // ordered the producer waits, and will retain its slot through submission.
  uint32_t Record(const Frame& frame, ID3D12Resource* color, stage_plan::Group group,
                  const Delivery* guides, bool after, uint32_t video_signature = 0, bool vulkan_lite = false,
                  native_fg_input::Receipt* layers = nullptr) noexcept {
    if (HoldingRuntimeLock() || frame.commands == nullptr || frame.queue == nullptr
        || frame.input == nullptr || color == nullptr || group.stage != stage_plan::Stage::PRESENT
        || group.begin >= kMaxNrPasses || group.count == 0 || group.count > kMaxNrPasses - group.begin) return 0;
    PresentNrColorWrite write;
    bool ready = false;
    GuardHook([&] {
      if (commands_ == nullptr) {
        if (!callback_.emplace()) return;
        monitor_ = {};
        commands_ = frame.commands;
        vulkan_lite_ = vulkan_lite;
        configuration_ = configuration_generation.load();
        plan_ = LiteAutomatic() ? stage_plan::LitePresent(RequestedStagePlan(false))
                                : stage_plan::Build({.pass_count = stack_passes.load(), .hook_point = kHookPresent});
        terminal_ = {.active = group.count != plan_.pass_count};
        present_frames_seen.fetch_add(1, std::memory_order_relaxed);
      }
      if (frame.commands != commands_) return;
      const EvaluateChainScope chain;
      const SourceStageScope source(this, true);
      // The VSR call between the two groups must not inherit an NR terminal.
      mixed_stage_terminal = terminal_;
      ready = RecordGroup(frame, color, group, guides, after, video_signature, &write, layers);
      terminal_ = std::exchange(mixed_stage_terminal, {});
    });
    if (!ready || !write.pass_count) return 0;
    if (!written_.pass_count) {
      written_ = write;
    } else {
      // The workload identifies the actual pass dimensions for FG pacing.
      // Fold both groups in execution order, including partial writeback.
      written_.pass_count += write.pass_count;
      written_.workload = (written_.workload ^ write.workload) * 1099511628211ull;
      if (write.motion_source || write.scene_motion != scene_feed::Source::NONE) written_.motion_source = write.motion_source;
      if (write.scene_motion != scene_feed::Source::NONE || write.scene_depth != scene_feed::Source::NONE) {
        written_.scene_motion = write.scene_motion;
        written_.scene_depth = write.scene_depth;
      }
    }
    return write.pass_count;
  }

  const PresentNrColorWrite& Written() const noexcept { return written_; }
  temporal_backend::VideoExtent GuideSize() const noexcept { return guide_size_; }

  void DiscardWrite() noexcept {
    written_ = {};
    guide_size_ = {};
  }

  void Submitted(ID3D12Fence* fence, uint64_t value, SceneBase scene = {}) noexcept {
    if (commands_ == nullptr) {
      monitor_ = {};
      return;
    }
    const bool submitted = fence != nullptr && value != 0 && value != UINT64_MAX;
    GuardHook([&] {
      std::optional<RuntimeLock> lock;
      if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
      if (status_) {
        // Native queues normally have an ExecuteCommandLists receipt. A
        // frontend whose queue did not cross that hook still reports the
        // exact private list's Execute and Signal, including a failed Signal.
        if (value != 0 && !status_->submitted.load()) {
          ID3D12CommandList* lists[]{commands_};
          const auto pending = submission::BeginSubmission(1, lists);
          submission::CompleteSubmission(pending, fence, value, {}, submitted);
          if (!pending.empty()) submitted_injections.fetch_add(1, std::memory_order_relaxed);
        }
        submission::DiscardOwnedRecording(commands_, submission::RecordingOwner::kOrdinaryPresent);
      }
      bool complete_color = written_.pass_count == plan_.pass_count && written_.pass_begin == 0;
      for (auto* stage : {before_.get(), after_.get()}) {
        if (stage == nullptr || !stage->recorded) continue;
        auto& recording = stage->recording;
        const bool complete = submitted && recording.output_ready && recording.group_complete;
        complete_color &= complete;
        if (recording.look_delivery) recording.look_delivery->Resolve(complete);
        ResolveAdaptiveDelivery(recording.adaptive_delivery, complete);
        if (!submitted) {
          // A discarded list can contain initial model creation and scratch
          // transitions. None of its predicted states may be reused.
          stage->Retire();
        } else if (!complete) {
          ResetPresentStreamHistory(&stage->stream);
        }
        recording = {};
        stage->recorded = false;
      }
      if (submitted && status_ && status_->submitted.load()) {
        if (fixed_recorded_) WarmPresentNeutralGuidesSubmitted(&fixed_);
        if (complete_color) monitor_.Submitted(written_);
        if (written_.pass_count) {
          // The neutral model needs no borrowed guide slot. Its color owner
          // still identifies the application that submitted the evaluation.
          if (!scene.output && written_.scene_motion == scene_feed::Source::NEUTRAL
              && written_.scene_depth == scene_feed::Source::PLANE) {
            scene = {monitor_.output, monitor_.scene_sequence};
          }
          scene.Record(fence, value, scene_feed::Consumer::NR, written_.scene_motion, written_.scene_depth);
        }
        CountPresentGuideUsage(written_.scene_motion, written_.scene_depth, estimated_, native_);
      }
      const SourceStageScope source(this, true);
      mixed_stage_terminal = terminal_;
    });
    commands_ = nullptr;
    fixed_recorded_ = false;
    status_.reset();
    DiscardWrite();
    estimated_ = native_ = false;
    callback_.reset();
  }

  void Presented(HRESULT result) noexcept {
    monitor_.Presented(result, split_);
    // A nonblocking retry reuses the already recorded colour.
    if (result != S_OK && result != DXGI_ERROR_WAS_STILL_DRAWING) {
      if (before_) before_->source.sequence = 0;
      if (after_) after_->source.sequence = 0;
    }
  }

 private:
  static bool ConfigureColor(PresentTarget* target, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE space) {
    const auto automatic = (space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ? 1u
        : space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? 2u
        : space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ? 3u : 0u);
    const bool fp16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const bool pq = fp16 || format == DXGI_FORMAT_R10G10B10A2_UNORM;
    auto encoding = present_encoding.load();
    if (encoding == 0 || (encoding == 2 && !pq) || (encoding == 3 && !fp16)) encoding = automatic;
    target->swapchain_format = format;
    if (encoding == 2 && pq) {
      target->hdr_mode = 2;
      target->hdr_color_space = reshade::api::color_space::hdr10_pq;
      target->units = {codec::Encoding::Pq, true, 10000.f, true};
    } else if (encoding == 3 && fp16) {
      target->hdr_mode = 1;
      target->hdr_color_space = reshade::api::color_space::scrgb;
      target->units = {codec::Encoding::Linear, true, 80.f, false};
    } else if (encoding == 1) {
      target->hdr_color_space = reshade::api::color_space::srgb;
    } else {
      return false;
    }
    SnapshotPresentRestoreConfiguration(target);
    target->ui_correction = present_ui_correction.load();
    if (target->hdr_mode == 0) return true;
    const float mod_white = present_white_source.load() == 0 ? present_mod_white.load() : 0.f;
    const float white = present_white_nits.load() > 0.f ? present_white_nits.load()
        : mod_white > 0.f ? mod_white : present_sdr_white.load() > 0.f ? present_sdr_white.load() : diffuse_white_nits.load();
    target->hdr_white_nits = white;
    target->hdr_white_source = "configured_present_white";
    target->hdr_encoding = V6EncodingConstant(target->units);
    target->hdr_dark_gate = V6DarkGate(target->units);
    target->hdr_pedestal_cap = codec::BlackPedestalCap(target->units);
    if (target->hdr_codec_mode != 1u && target->hdr_codec_mode != 3u) {
      target->divisor = codec::PresentDivisor(target->units, white, paper_white_scale.load(), pq_calibration.load());
    }
    return true;
  }

  bool RecordGroup(const Frame& frame, ID3D12Resource* color, stage_plan::Group group,
                   const Delivery* delivery, bool after, uint32_t video_signature, PresentNrColorWrite* write,
                   native_fg_input::Receipt* layers) {
    if (!enabled.load()) {
      CountNrDecline(NrDeclineReason::kNrDisabledEvaluation);
      return false;
    }
    if (NrYieldsToForeign()) {
      CountNrDecline(NrDeclineReason::kForeignNr);
      return false;
    }
    if (teardown_pending.load()) {
      CountNrDecline(NrDeclineReason::kTeardownPending);
      return false;
    }
    PresentTarget target;
    const auto desc = color->GetDesc();
    if (!ConfigureColor(&target, desc.Format, frame.color_space)) {
      CountNrDecline(NrDeclineReason::kPresentFormat);
      return false;
    }
    using scene_feed::Source;
    const auto* guides = delivery != nullptr ? &delivery->guides : nullptr;
    const auto motion_source = guides && guides->result == temporal_backend::Result::READY
        ? StandaloneMotionSource(*delivery) : Source::NONE;
    const auto depth_source = guides && (guides->result == temporal_backend::Result::READY
        || guides->result == temporal_backend::Result::WARMING) ? StandaloneDepthSource(*delivery) : Source::NONE;
    const auto selected = scene_feed::Select(scene_feed::Consumer::NR, motion_source, depth_source, PreferEstimatedMotion());
    const bool motion_ready = motion_source != Source::NONE && selected.motion == motion_source;
    const bool depth_ready = depth_source != Source::NONE && selected.depth == depth_source;
    const bool native_motion = motion_ready && delivery->HasNativeMotion();
    target.scene_motion = selected.motion;
    target.scene_depth = selected.depth;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(commands_->GetDevice(IID_PPV_ARGS(&device))) || !InstallQueueCompletionHooks(frame.queue)) {
      CountNrDecline(NrDeclineReason::kPresentBusy);
      return false;
    }
    if (!status_) PrimeNgxLoaderSymbols(device.Get());
    uintptr_t frontend = 0, backbuffer = 0;
    if (!status_ && frame.buffer_generation && frame.application_attempt && !ordinary_present_event_attempts.empty()) {
      frontend = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(frame.application));
      backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(frame.application_color));
    }
    const BridgeDeviceLock device_lock;
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) {
      CountNrDecline(NrDeclineReason::kPresentBusy);
      return false;
    }
    RuntimeLock lock(runtime_mutex);
    if (configuration_ != configuration_generation.load() || group.begin + group.count > plan_.pass_count) {
      CountNrDecline(NrDeclineReason::kStagePlanUnavailable);
      return false;
    }
    if (!status_) {
      monitor_ = MonitorColor::Match(frontend, backbuffer, configuration_);
      if (stage_plan::UsesLitePresent(plan_) && !vulkan_lite_) {
        if (bridge::IsCarrierProcess()) {
          if (!carrier_lite_.Take(frame)) return false;
        } else if (!TakeLitePresent(monitor_.attempt)) {
          return false;
        }
      }
    }
    target.adaptive_output = monitor_.output;
    if (group.count == plan_.pass_count) {
      split_.reset();
      auto& inactive = after ? before_ : after_;
      if (inactive) {
        inactive->Retire();
        inactive.reset();
      }
    }
    auto decline = NrDeclineReason::kNrRuntimeUnavailable;
    if (!EnsureDirectRuntime(commands_, &decline, false)) {
      CountNrDecline(decline);
      return false;
    }
    // The companion publishes normalized full-source UVs and inverted
    // depth. Keep that grid across VSR, even for the higher-resolution pass.
    const auto grid = (motion_ready ? guides->motion : depth_ready ? guides->depth : frame.input)->GetDesc();
    const auto width = static_cast<uint32_t>(grid.Width);
    const auto height = grid.Height;
    FeatureState contract;
    contract.input_width = width;
    contract.input_height = height;
    contract.has_motion_scale_x = contract.has_motion_scale_y = true;
    contract.motion_scale_x = static_cast<float>(width);
    contract.motion_scale_y = static_cast<float>(height);
    contract.create_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    if (width < desc.Width || height < desc.Height) contract.create_flags |= NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
    const bool needs_fixed = !motion_ready || !depth_ready;
    if (needs_fixed && !EnsureFixedPresentGuides(fixed_, device.Get(), contract, Source::PLANE)) {
      CountNrDecline(NrDeclineReason::kWorksetSetupFailed);
      return false;
    }
    auto* motion = motion_ready ? guides->motion : fixed_.motion;
    auto* depth = depth_ready ? guides->depth : fixed_.depth;
    auto& owner = after ? after_ : before_;
    if (!owner) owner = std::make_unique<Stage>();
    auto& stage = *owner;
    auto& stream = stage.stream;
    target.swapchain_identity = reinterpret_cast<uintptr_t>(frame.application);
    target.base_frame = {.kind = present_frame_policy::SourceKind::APPLICATION,
        .source = target.swapchain_identity, .generation = frame.buffer_generation,
        .sequence = frame.application_attempt, .output_epoch = frame.buffer_generation,
        .pass_begin = group.begin, .pass_count = group.count, .roles = ((1u << group.count) - 1u) << group.begin};
    target.diagnostic_source_generation = frame.buffer_generation;
    const auto input_passes = (after && before_ && before_->recording.output_ready ? before_->recording.model_pass_mask : 0u);
    if (stage.source.generation && !present_frame_policy::SameSource(stage.source, target.base_frame)) stage.Retire();
    const bool input_changed = !stage.source.sequence || stage.input_passes != input_passes
        || (after && stage.video_signature != video_signature);
    target.temporal_reset = present_frame_policy::NeedsReset(stage.source, target.base_frame, stage.source.sequence,
        delivery && delivery->reset, input_changed);
    if (target.temporal_reset) {
      ResetPresentStreamHistory(&stream, kResetSourceChange);
    }
    stage.source = target.base_frame;
    stage.input_passes = input_passes;
    stage.video_signature = video_signature;
    target.stage_execution_plan = &plan_;
    target.video_group = group;
    target.nr_color_write = write;
    if (layers && layers->hudless.texture) target.native_layers = layers;
    target.domain = present_restore_scope::Domain::FINAL_PRESENT;
    target.original_signed_runtime = true;
    target.output_state = D3D12_RESOURCE_STATE_COMMON;
    if (!after) {
      // The frontend retains this base for later dirty updates. RecordInline
      // snapshots it directly and writes only the separate pre-VSR target.
      target.source_color = frame.input;
      target.source_color_state = D3D12_RESOURCE_STATE_COMMON;
    }
    target.workset_key = reinterpret_cast<const ID3D12Resource*>(&stream);
    target.temporal_source_time_ns = SteadyNowNs();
    target.temporal_visible = {.width = width, .height = height};
    if (!motion_ready || !delivery->reconstructed_motion) {
      target.nr_motion_source = motion_ready ? delivery->motion_source : Motion::UNAVAILABLE;
    }
    if (guides != nullptr) {
      if (motion_ready && delivery->motion_source == Motion::AMD_ESTIMATED) {
        monitor_.amd_analysis = delivery->amd_analysis;
      }
      target.temporal_source_generation = guides->source_generation;
      target.temporal_source_sequence = guides->source_sequence;
      using Binding = temporal_backend::client::DepthBindingDx12;
      BindTemporalPresentGuides(&target, *guides, motion_ready, depth_ready,
          delivery->depth_binding == Binding::FIXED_PLANE);
    }
    const std::array handles{stream.Handle()};
    ObserveTemporalGuideSources(handles, &stream.temporal_guide_sources, native_motion ? 1u : motion_ready ? 4u : 0u);
    for (uint32_t i = 0; i < group.count; ++i) {
      target.pass_transfer_strength[i] = target.pass_transfer_strength[group.begin + i];
      target.pass_color_strength[i] = target.pass_color_strength[group.begin + i];
    }
    auto& block = FillPresentBlock(&stream, color, motion, depth, contract, static_cast<uint32_t>(desc.Width), desc.Height, 1.f, 0);
    if (!status_) {
      submission::OnCommandListReset(commands_);
      submission::SetRecordingOwner(commands_, submission::RecordingOwner::kOrdinaryPresent);
      status_ = submission::ObserveRecording(commands_);
      ObserveGameFrame(contract);
      native_ = native_motion;
      estimated_ = (motion_ready && !native_motion) || (depth_ready && !delivery->native_depth);
    }
    // Both groups share this recording. Only a successful queue submission
    // allows the next recording to reuse the uploaded zero MV and 0.5 depth.
    if (needs_fixed && !fixed_.initialized && !fixed_recorded_) {
      RecordWarmPresentNeutralGuides(&fixed_, commands_);
      fixed_recorded_ = true;
    }
    if (!after && group.count < plan_.pass_count && monitor_.output) {
      if (!split_) {
        // Geometry reporting is optional even when the tracker is available.
        try {
          split_ = std::make_shared<PresentStream::VideoCompletion>();
        } catch (const std::bad_alloc&) {
          // Leave this frame uninstrumented.
        }
      }
      if (split_) {
        if (split_->output != monitor_.output || split_->reset_epoch != monitor_.reset_epoch
            || split_->source_generation != frame.buffer_generation || split_->split != group.count
            || split_->count != plan_.pass_count) {
          *split_ = {.output = monitor_.output, .reset_epoch = monitor_.reset_epoch,
              .source_generation = frame.buffer_generation, .split = group.count, .count = plan_.pass_count};
        }
        split_->Poll(target.temporal_source_time_ns);
        if (!split_->recording || !split_->accepted) {
          split_->recording.reset();
          split_->accepted = false;
          split_->pending.sequence = 0;
          target.video_completion = &split_->pending;
        }
      }
    } else if (after && split_ && split_->recording == status_ && !split_->accepted
               && split_->attempt == monitor_.attempt.serial && split_->split == group.begin
               && before_ && before_->recorded && before_->source.sequence == frame.application_attempt
               && before_->source.generation == frame.buffer_generation) {
      target.video_completion = &split_->pending;
    }
    target.game_frame_observed = true;
    gate_ever_opened.store(true, std::memory_order_relaxed);
    const EvaluateInFlightScope attempt(true);
    stage.recorded = true;
    bool touched = false;
    const bool accepted = ProcessInline(commands_, stream.Handle(), &block, &touched, &target, &stage.recording);
    if (accepted && stage.recording.output_ready && stage.recording.model_recorded && write->pass_count) {
      write->scene_motion = selected.motion;
      write->scene_depth = selected.depth;
    }
    if (target.video_completion && target.video_completion->sequence && accepted
        && stage.recording.output_ready && stage.recording.group_complete
        && stage.recording.model_pass_mask == (1u << group.count) - 1u) {
      // RecordInline already tracks each output as kOutputColor at copyback.
      if (after) {
        split_->colors[1] = color;
      } else {
        split_->recording = status_;
        split_->attempt = monitor_.attempt.serial;
        split_->colors = {color, nullptr};
      }
    }
    if (accepted && stage.recording.output_ready && (write->motion_source || write->scene_motion != Source::NONE)) {
      guide_size_ = {width, height};
    }
    if (touched) {
      submission::TrackUse(commands_, motion);
      submission::TrackUse(commands_, depth);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    RecordInjectionCpu(target.temporal_source_time_ns, &stage.recording.evaluate_cpu);
#else
    RecordInjectionCpu(target.temporal_source_time_ns);
#endif
    return accepted && stage.recording.output_ready;
  }

  std::unique_ptr<Stage> before_, after_;
  WarmPresentNeutralGuides fixed_;
  bool fixed_recorded_ = false;
  std::optional<CallbackScope> callback_;
  ID3D12GraphicsCommandList* commands_ = nullptr;
  std::shared_ptr<submission::RecordingStatus> status_;
  MonitorColor monitor_;
  CarrierLiteTurn carrier_lite_;
  std::shared_ptr<PresentStream::VideoCompletion> split_;
  PresentNrColorWrite written_;
  temporal_backend::VideoExtent guide_size_{};
  stage_plan::Plan plan_;
  bool vulkan_lite_ = false;
  uint64_t configuration_ = 0;
  MixedStageTerminal terminal_;
  bool estimated_ = false, native_ = false;
};

}  // namespace video
