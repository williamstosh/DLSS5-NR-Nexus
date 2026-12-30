/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "dlss_mfg_live_rate.hpp"
#include "legacy_xefg_handoff.hpp"
#include "dlss_mfg_xefg.hpp"
#include "frayxel_stream.hpp"
#include "standalone_xefg_present_adapter.hpp"

namespace renodx::addons::dlss5::temporal_backend::dlss_mfg {

namespace guides = standalone_xefg_present;

// Only the candidate that owns this physical window subscribes to its receipts.
struct WindowLifecycle {
  virtual ~WindowLifecycle() = default;
  virtual void Presented(HRESULT result, bool interpolated) noexcept = 0;
  virtual void Retired(bool drained_and_closed) noexcept = 0;
};

// The DXGI frontend already copies each completed base into the current
// physical buffer. Both models consume the same pair on Streamline's worker.
class Window {
 public:
  Window(std::shared_ptr<sl_output::Session> session, guides::ResolveInputs resolve, uint32_t interpolations,
         WindowRead<uint32_t> read_rate,
         std::shared_ptr<sl_output::Session::OutputEvidence> evidence = {}, void* resolve_context = nullptr,
         std::shared_ptr<sdk::Runtime> xefg = {}, sdk::tensor::NativeInterface native = nullptr,
         bool tensor_requested = false, std::shared_ptr<WindowLifecycle> lifecycle = {}, int frayxel_quality = -1,
         WindowRead<bool> read_frayxel_hud = {})
      : session_(std::move(session)), resolve_(resolve), resolve_context_(resolve_context), startup_multiplier_(interpolations + 1),
        read_rate_(read_rate), output_evidence_(std::move(evidence)), xefg_(std::move(xefg)), native_(native), lifecycle_(std::move(lifecycle)), frayxel_quality_(frayxel_quality), read_frayxel_hud_(read_frayxel_hud) {
    live_rate_.status.tensor_requested = xefg_ && tensor_requested;
  }

  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;

  ~Window() {
    bool drained = true;
    if (chain_ != nullptr) {
      if (FAILED(Drain()) && SUCCEEDED(device_->GetDeviceRemovedReason())) {
        // No proof of completion even after resealing the queue. Retain all
        // GPU operands, including the descriptors and command allocators.
        buffers_.release();
        drained = false;
      }
      chain_.Reset();
    }
    session_->ReportInputRetirement(drained);
    const auto result = session_->Close();
    if (lifecycle_) lifecycle_->Retired(drained && SUCCEEDED(result));
  }

  WindowResult Initialize(const CreateWindowDx12& info, std::span<const std::byte> shader, IDXGIOutput* restrict_output,
                          IDXGISwapChain4** output) {
    if (info.queue == nullptr || info.factory == nullptr || info.description == nullptr || resolve_ == nullptr
        || output == nullptr || info.abi_version != WINDOW_ABI_VERSION) return WindowResult::INVALID_INPUT;
    *output = nullptr;
    if (xefg_ && xefg_->image_state != sdk::compatibility::State::ENABLED
        && xefg_->image_state != sdk::compatibility::State::EDIT_REJECTED) return WindowResult::INVALID_INPUT;
    queue_ = info.queue;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(queue_->GetDevice(IID_PPV_ARGS(&device_))) || FAILED(info.factory->QueryInterface(IID_PPV_ARGS(&factory)))
        || FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))
        || (frayxel_quality_ < 0 && !buffers_->processor.Initialize(device_.Get(), shader))) return WindowResult::FAILED;
    if (frayxel_quality_ < 0) {
      for (auto& slot : buffers_->slots) {
        slot.inputs.reserve(7);
        if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
            || FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                                 IID_PPV_ARGS(&slot.commands)))
            || FAILED(slot.commands->Close())) return WindowResult::FAILED;
      }
    }
    if (frayxel_quality_ >= 0) {
      if (!info.library_path || xefg_) return WindowResult::INVALID_INPUT;
      frayxel_ = std::make_unique<frayxel::Stream>();
      const auto path = std::filesystem::path(info.library_path).parent_path() / L"frayxel" / L"frayxel_d3d12.dll";
      if (!frayxel_->Initialize(queue_.Get(), path, frayxel_quality_, native_)) return WindowResult::FAILED;
    }
    ComPtr<IDXGISwapChain1> proxy;
    const auto hr = session_->Create(factory.Get(), queue_.Get(), info.window, info.description, info.fullscreen,
                                     restrict_output, &proxy);
    if (FAILED(hr) || FAILED(proxy.As(&chain_))) return WindowResult::FAILED;
    maximum_ = session_->host.MaximumInterpolations();
    if (xefg_) maximum_ = std::min(maximum_, XeFgModel::Capacity(*xefg_));
    if (frayxel_) {
      if (FAILED(session_->host.PrepareColorOnly())) return WindowResult::FAILED;
      maximum_ = std::min(maximum_, frayxel_->Capacity());
    }
    startup_multiplier_ = session_->ConfiguredMultiplier(startup_multiplier_, maximum_);
    if (session_->provider.NativeInference() == (xefg_ != nullptr || frayxel_ != nullptr) || startup_multiplier_ - 1 > maximum_
        || !session_->host.Supports(*info.description, info.color_space, startup_multiplier_ - 1)) {
      return WindowResult::INVALID_INPUT;
    }
    if (frayxel_ && FAILED(chain_->SetPrivateData(HOST_GUI_SEPARATE_FP16_DXGI, sizeof(HOST_GUI_SEPARATE_FP16_DXGI_VERSION),
                                                  &HOST_GUI_SEPARATE_FP16_DXGI_VERSION))) return WindowResult::FAILED;
    PublishLiveRate();
    if (FAILED(chain_.CopyTo(output))) return WindowResult::FAILED;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (frayxel_) { frayxel_->RegisterStandaloneHdrRoiOwner(); }
#endif
    return WindowResult::READY;
  }

  WindowResult Prepare(const WindowFrameDx12* source, WindowReceiptDx12* receipt) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto result = PrepareSource(source, receipt);
    if (frayxel_ && xefg_stage_timing::Enabled()) {
      const auto failure = session_->FirstFailure();
      if (*failure.reason && !traced_failure_geometry_) {
        static constexpr const char* roles[]{"Backbuffer", "Interpolated", "Real"};
        for (uint32_t i = 0; i < failure.provider.shapes.size(); ++i) {
          const auto& shape = failure.provider.shapes[i];
          TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelSessionFailureGeometry", TraceLoggingLevel(5),
              TraceLoggingString(roles[i], "Role"), TraceLoggingString(failure.reason, "Failure"),
              TraceLoggingUInt64(shape.width, "Width"), TraceLoggingUInt32(shape.height, "Height"),
              TraceLoggingUInt32(shape.format, "Format"), TraceLoggingUInt32(shape.mip_levels, "Mips"),
              TraceLoggingUInt32(shape.layers, "Layers"), TraceLoggingUInt32(shape.samples, "Samples"),
              TraceLoggingUInt32(shape.x, "X"), TraceLoggingUInt32(shape.y, "Y"),
              TraceLoggingUInt32(shape.rect_width, "RectWidth"), TraceLoggingUInt32(shape.rect_height, "RectHeight"));
        }
        traced_failure_geometry_ = true;
      }
      TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelWindowPrepare", TraceLoggingLevel(5),
          TraceLoggingUInt32(static_cast<uint32_t>(result), "Result"),
          TraceLoggingBool(source && source->enabled, "InputEnabled"),
          TraceLoggingBool(source && source->media.identified, "Media"),
          TraceLoggingBool(source && source->discontinuity, "Reset"),
          TraceLoggingUInt64(source ? source->source_epoch : 0, "Epoch"),
          TraceLoggingUInt64(source ? source->source_sequence : 0, "Sequence"),
          TraceLoggingPointer(source ? source->complete_base : nullptr, "Base"),
          TraceLoggingPointer(source ? source->producer_fence : nullptr, "SourceFence"),
          TraceLoggingUInt64(source ? source->producer_value : 0, "SourceValue"),
          TraceLoggingUInt32(maximum_, "Capacity"), TraceLoggingBool(session_->Unavailable(), "SessionUnavailable"),
          TraceLoggingBool(session_->host.ColorOnlyRejected(), "ColorOnlyRejected"),
          TraceLoggingString(failure.reason, "FirstFailure"), TraceLoggingString(failure.stage, "FailureStage"),
          TraceLoggingInt32(static_cast<int32_t>(failure.present_result), "FailureResult"),
          TraceLoggingInt32(static_cast<int32_t>(failure.activation_result), "FailureActivation"),
          TraceLoggingUInt32(failure.provider.evaluations, "FailureEvaluations"),
          TraceLoggingUInt32(failure.provider.requested_phases, "FailurePhases"),
          TraceLoggingUInt32(failure.provider.rejected, "FailureRejected"),
          TraceLoggingUInt32(failure.provider.disabled, "FailureDisabled"),
          TraceLoggingBool(failure.provider.feature_bound, "FailureFeatureBound"),
          TraceLoggingBool(failure.provider.incomplete, "FailureIncomplete"),
          TraceLoggingBool(failure.provider.callbacks_retired, "FailureCallbacksRetired"),
          TraceLoggingUInt32(failure.provider.recorded_mask, "FailureRecordedMask"),
          TraceLoggingUInt64(failure.provider.backbuffer_frame_id, "FailureFrameId"),
          TraceLoggingUInt32(failure.token, "FailureToken"),
          TraceLoggingUInt32(failure.presented, "FailureReported"),
          TraceLoggingUInt32(failure.status, "FailureStatus"),
          TraceLoggingBool(failure.state_valid, "FailureStateValid"),
          TraceLoggingBool(failure.reset, "FailureReset"),
          TraceLoggingUInt64(failure.input_value, "FailureInputValue"),
          TraceLoggingBool(frayxel_recovery_pending_, "RecoveryPending"),
          TraceLoggingHResult(frayxel_recovery_result_, "RecoveryResult"),
          TraceLoggingInt32(static_cast<int32_t>(status_.sdk_return_code), "LastResult"),
          TraceLoggingBool(pending_.frame.enabled, "Queued"));
    }
    return result;
#else
    return PrepareSource(source, receipt);
#endif
  }

 private:
  WindowResult PrepareSource(const WindowFrameDx12* source, WindowReceiptDx12* receipt) noexcept {
    if (source == nullptr || receipt == nullptr) return WindowResult::INVALID_INPUT;
    if (frayxel_ && pending_.frame.enabled) {
      frayxel_->End(nullptr, 0, false);
      frayxel_base_.Reset();
    }
    pending_ = {};
    *receipt = {.result = WindowResult::WARMING, .backend_sequence = ++status_.backend_sequence,
                .source_epoch = source->source_epoch, .source_sequence = source->source_sequence,
                .color_version = source->color_version};
    if (frayxel_recovery_pending_ && source->enabled && frayxel_->InputsRetired()) {
      // A partial accepted host group must never be replayed. Retire its
      // real feature once the actual GPU readers have retired, then seed a
      // new temporal history on the next original B of the same writer.
      frayxel_recovery_pending_ = false;
      frayxel_->Invalidate();
      const auto result = session_->ReopenReleasedProvider();
#if defined(NR_NEXUS_DEV_CONTROL)
      frayxel_recovery_result_ = result;
      if (xefg_stage_timing::Enabled()) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelBindingRecovery", TraceLoggingLevel(5),
                          TraceLoggingUInt64(source->source_epoch, "Epoch"),
                          TraceLoggingUInt64(source->source_sequence, "Sequence"),
                          TraceLoggingBool(true, "InputsRetired"),
                          TraceLoggingBool(session_->provider.BindingRetired(), "BindingRetired"),
                          TraceLoggingHResult(result, "Result"));
      }
#endif
      if (FAILED(result)) status_.sdk_return_code = result;
    }
    if (!source->enabled || source->media.identified || (!frayxel_ && (source->motion == nullptr || source->depth == nullptr))
        || source->source_epoch == 0 || source->source_sequence == 0 || session_->Unavailable()
        || FAILED(static_cast<HRESULT>(status_.sdk_return_code))) {
      live_rate_.RecordFixed(false);
      return receipt->result = WindowResult::DISABLED;
    }
    const auto control = session_->CaptureDynamicControl();
    const auto multiplier = (read_rate_ != nullptr
        ? session_->SelectMultiplier(live_rate_, read_rate_(), startup_multiplier_, maximum_, control)
        : startup_multiplier_);
    // Only the matching successful Present may arm a subsequent step.
    live_rate_.RecordFixed(false);
    PublishLiveRate();
    // A denied startup rate has no accepted generated-output fallback yet.
    // The frontend presents B normally until the player selects another rate.
    if (multiplier == 0) return receipt->result;

    if (frayxel_) return PrepareFrayxel(*source, receipt, multiplier, control.options);
    guides::FrameInputs resolved;
    resolved.complete_base = {.texture = source->complete_base != nullptr ? source->complete_base
                                      : source->ui == nullptr ? source->final_color : nullptr,
                              .state = source->color_state};
    resolved.complete_base_known = resolved.complete_base.texture != nullptr;
    resolved.motion.texture = source->motion;
    resolved.depth.texture = source->depth;
    resolved.ui.texture = source->ui;
    resolve_(source, chain_.Get(), &resolved, resolve_context_);
    if (!resolved.camera.available || !resolved.complete_base_known) return receipt->result;
    if (source->ui && !resolved.hudless.texture && source->final_color != source->complete_base) {
      resolved.hudless = {.texture = source->final_color, .state = source->color_state,
                          .offset = resolved.complete_base.offset, .extent = resolved.complete_base.extent};
    }
    if (++present_id_ == 0) ++present_id_;
    auto frame = guides::BuildGuidedFrame(source, resolved, {}, present_id_, status_, true);
    auto& slot = buffers_->slots[next_slot_];
    const auto base = sdk::Extent(frame.base);
    const auto motion = sdk::Extent(frame.motion);
    const auto depth = sdk::Extent(frame.depth);
    if (!base.x || !base.y || !motion.x || !motion.y || motion.x != depth.x || motion.y != depth.y) {
      return receipt->result = WindowResult::INVALID_INPUT;
    }
    if (xefg_ && frame.do_not_wait && fence_->GetCompletedValue() < slot.fence_value) return receipt->result;
    if (FAILED(Wait(slot.fence_value)) || FAILED(slot.allocator->Reset())
        || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return receipt->result = WindowResult::FAILED;
    slot.layer_view.Abandon();
    slot.input_motion.Retire(session_->host, &buffers_->previous_motion);
    slot.inputs.clear();
    slot.inputs.emplace_back(frame.motion.texture);
    slot.inputs.emplace_back(frame.depth.texture);
    if (frame.hudless.texture) slot.inputs.emplace_back(frame.hudless.texture);
    if (frame.ui.texture) slot.inputs.emplace_back(frame.ui.texture);
    auto adapted_depth = frame.depth;
    auto adapted_motion = frame.motion;
    auto depth_state = slot.depth_state;
    const bool dilate = motion.x == base.x && motion.y == base.y;
    bool valid = sdk::RecordHudlessColor(device_.Get(), queue_.Get(), &buffers_->hudless_pass, &slot,
                                         static_cast<UINT>(next_slot_), &frame);
    if (valid && (frame.shared_depth_policy || frame.device_depth.Needed())) {
      valid = sdk::RecordGuideDepth(device_.Get(), &buffers_->processor, &slot, frame, source->inverted_depth,
                                    &depth_state, &adapted_depth);
    }
    if (valid && dilate) {
      adapted_motion.texture = sdk::RecordGuideMotion(&buffers_->processor, &slot, frame, adapted_depth, source->inverted_depth);
      adapted_motion.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      valid = adapted_motion.texture != nullptr;
    }
    if (valid && xefg_) {
      const recording::Configuration config{
          .width = base.x, .height = base.y, .format = frame.base.texture->GetDesc().Format,
          .flags = (source->inverted_depth ? XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH : 0u)
                 | (source->premultiplied_ui ? 0u : XEFG_SWAPCHAIN_INIT_FLAG_UITEXTURE_NOT_PREMUL_ALPHA),
          .interpolations = XeFgModel::Capacity(*xefg_)};
      auto& model = buffers_->model;
      if (!model || model->failed || model->recorder.Format() != config) {
        try {
          model = XeFgModel::Create(device_.Get(), xefg_, native_, config);
        } catch (const std::bad_alloc&) {
          model.reset();
        }
      }
      slot.model = model;
      valid = model && slot.Snapshot(device_.Get(), frame, adapted_depth, adapted_motion, previous_);
    }
    if (valid && (slot.input_motion.RecordDirect(session_->host, device_.Get(), slot.commands.Get(), frame, motion) || xefg_)) {
      slot.inputs.emplace_back(frame.base.texture);
    }
    namespace lv = ui::layer_view;
    if (valid && lv::ObserveWanted(lv::Reader::FG)) {
      try {
        const auto plane = [](const sdk::Resource& image) {
          const auto size = sdk::Extent(image);
          return lv::Dx12Plane(image.texture, image.offset.x, image.offset.y, size.x, size.y);
        };
        const auto snapshot = [](const recording::Image& image) {
          return lv::Dx12Plane(image.resource, image.x, image.y, image.width, image.height);
        };
        auto mv = xefg_ ? snapshot(slot.source.motion) : plane(adapted_motion);
        auto dv = xefg_ ? snapshot(slot.source.depth) : plane(adapted_depth);
        const auto cv = xefg_ ? snapshot(slot.source.hudless.resource ? slot.source.hudless : slot.source.color)
                             : plane(frame.hudless.texture ? frame.hudless : frame.base);
        if (frame.shared_depth_policy == DepthPolicy::FIXED_PLANE) dv.origin = lv::Origin::PLANE;
        lv::Details details{.api = lv::Api::DX12, .consumer = lv::Reader::FG,
            .device = reinterpret_cast<uintptr_t>(device_.Get()), .context = reinterpret_cast<uintptr_t>(this),
            .color = cv.resource, .epoch = frame.source_epoch, .sequence = frame.source_sequence,
            .motion = mv, .depth = dv, .motion_scale_x = frame.constants.motionVectorScaleX,
            .motion_scale_y = frame.constants.motionVectorScaleY, .jitter_x = frame.constants.jitterOffsetX,
            .jitter_y = frame.constants.jitterOffsetY, .jitter_known = true,
            .reset = frame.constants.resetHistory != 0, .depth_direction_known = true,
            .depth_near_one = source->inverted_depth, .camera_known = true,
            .render_width = mv.region.width, .render_height = mv.region.height,
            .output_width = base.x, .output_height = base.y};
        std::ranges::copy(frame.constants.projectionMatrix, details.camera.begin());
        // Native DLSS-G's SL constants normalize by the underlying image grid,
        // not the tagged rectangle. The Intel model receives pixel factors.
        const auto motion_grid = reinterpret_cast<ID3D12Resource*>(mv.resource)->GetDesc();
        const auto sw = xefg_ ? mv.region.width : static_cast<float>(motion_grid.Width);
        const auto sh = xefg_ ? mv.region.height : static_cast<float>(motion_grid.Height);
        lv::Inputs view{.depth = dv.region, .motion = mv.region, .current = cv.region,
            .motion_to_uv_x = details.motion_scale_x / sw, .motion_to_uv_y = details.motion_scale_y / sh,
            .depth_direction_known = true, .depth_near_one = source->inverted_depth,
            .picture_encoding = lv::OutputEncoding(source->color_space)};
        constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        slot.layer_view.Record(buffers_->layer_view, slot.commands.Get(), details, view,
            {.depth = lv::Dx12Read(dv, true), .motion = lv::Dx12Read(mv), .current = lv::Dx12Read(cv)},
            {xefg_ ? read : adapted_depth.state, xefg_ ? read : adapted_motion.state,
             xefg_ ? read : frame.hudless.texture ? frame.hudless.state : frame.base.state},
            fence_.Get());
      } catch (...) {}
    }
    // On a failed close/wait the list never reached the GPU.
    struct PreviewDispatch {
      lv::OwnedGuideCapture& capture;
      bool submitted = false;
      ~PreviewDispatch() { if (!submitted) capture.Abandon(); }
    } preview_dispatch{slot.layer_view};
    if (FAILED(slot.commands->Close()) || !valid) return receipt->result = WindowResult::INVALID_INPUT;
    const auto depend = [this](ID3D12Fence* ready, uint64_t value) {
      return ready ? value != 0 && SUCCEEDED(queue_->Wait(ready, value)) : value == 0;
    };
    if (!depend(frame.producer_fence, frame.producer_value) || !depend(frame.guides_fence, frame.guides_value)
        || !depend(frame.depth.producer_fence, frame.depth.producer_value)
        || !depend(frame.motion.producer_fence, frame.motion.producer_value)
        || (frame.hudless.texture && !depend(frame.hudless.producer_fence, frame.hudless.producer_value))
        || (frame.ui.texture && !depend(frame.ui.producer_fence, frame.ui.producer_value))) {
      return receipt->result = WindowResult::FAILED;
    }

    session_->BeginFrame(frame.source_epoch, frame.source_sequence, false);
    session_->BeginSubmit(frame.source_epoch, frame.source_sequence);
    ID3D12CommandList* work[]{slot.commands.Get()};
    queue_->ExecuteCommandLists(1, work);
    preview_dispatch.submitted = true;
    slot.layer_view.Submitted();
    slot.depth_state = depth_state;
    const auto tag = [](const sdk::Resource& image) {
      return sl_output::Texture{image.texture, image.state, image.offset, sdk::Extent(image)};
    };
    pending_.frame = {.base = tag(frame.base), .motion = tag(adapted_motion), .depth = tag(adapted_depth),
                      .hudless = tag(frame.hudless), .ui = tag(frame.ui), .constants = frame.constants,
                      .source_epoch = frame.source_epoch, .source_sequence = frame.source_sequence,
                      .color_version = frame.color_version, .present_id = frame.present_id,
                      .interpolations = multiplier - 1, .color_space = source->color_space,
                      .camera_valid = true, .inverted_depth = source->inverted_depth, .motion_dilated = dilate, .enabled = true,
                      .dynamic = control.options};
    pending_.dynamic_snapshot = true;
    if (xefg_) {
      pending_.phases = {.context = &slot, .acquire = &GuideSlot::Acquire};
      // The provider returns a full raster with the Intel UI already
      // composed. Let SL schedule it using the exact same retained guides.
      pending_.frame.base = pending_.frame.hudless = pending_.frame.ui = {};
      pending_.frame.motion.texture = slot.source.motion.resource;
      pending_.frame.depth.texture = slot.source.depth.resource;
      pending_.frame.motion.state = pending_.frame.depth.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      if (!slot.previous) pending_.frame.constants.resetHistory = 1;
    } else {
      pending_.frame.clip_to_previous = resolved.camera.clip_to_previous;
    }
    ++status_.prepared_sources;
    // Establish a read point even if the frontend cancels this source before
    // Present. Extend it below through the actual SL input-consumption fence.
    if (FAILED(Seal(&slot, receipt))) {
      pending_ = {};
      return receipt->result = WindowResult::FAILED;
    }
    return receipt->result = WindowResult::READY;
  }

 public:
  HRESULT Present(UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
    if (flags & DXGI_PRESENT_TEST) return chain_->Present(sync, flags);
    if (!receipt) return E_POINTER;
    status_.enabled = false;
    namespace lv = ui::layer_view;
    const auto& frame = pending_.frame;
    sl_output::Submission submission;
    const auto result = session_->Present(chain_.Get(), sync, flags, frame.enabled ? &pending_ : nullptr, {}, &submission);
    const auto& actual = submission.host;
    if (lifecycle_) lifecycle_->Presented(result, (xefg_ || frayxel_) && submission.interpolated && actual.presented > 1);
    session_->UpdateRate(&live_rate_.status, submission, result, maximum_);
    if (frame.enabled) {
      // This is the SDK's presenting queue, also used for all reads and
      // rewrites of these slots. D3D12 DLSS-G orders that client queue; the
      // input-consumption fence is required for a different writer queue.
      // Seal the same queue tail before releasing or reusing inputs on CPU.
      auto& slot = buffers_->slots[next_slot_];
      // If SL chose 1x it can legitimately omit Evaluate. Advance Frayxel's
      // history on the real B, without generating images or enabling fallback.
      bool fx_recorded = false;
      if (frayxel_) {
        fx_recorded = frayxel_->Recorded();
        if (!fx_recorded && result == S_OK && actual.result == sl::Result::eOk && frayxel_base_) {
          frayxel_->TrackBase(frayxel_base_.Get(), frayxel_base_state_);
        }
      }
      const auto sealed = Seal(&slot, receipt);
      if (frayxel_) {
        auto* reader = actual.input_fence && actual.input_value ? actual.input_fence.Get() : fence_.Get();
        const auto value = actual.input_fence && actual.input_value ? actual.input_value : SUCCEEDED(sealed) ? slot.fence_value : 0;
        const bool valid = frayxel_->ValidGroup();
        const auto& provider = submission.provider;
        const bool accepted = result == S_OK && actual.result == sl::Result::eOk
            && (!provider.incomplete || provider.callbacks_retired) && provider.rejected == 0;
        const bool retired = frayxel_->End(reader, value, accepted);
        submission.interpolated &= fx_recorded && valid && retired;
        if (submission.interpolated) frayxel_recovery_attempted_ = false;
        if (!frayxel_recovery_attempted_ && retired && SUCCEEDED(sealed) && result == S_OK
            && actual.enabled && actual.state_valid && actual.status == 0 && actual.result == sl::Result::eOk
            && actual.activation_result == sl::Result::eOk && session_->Unavailable()
            && provider.incomplete && !provider.callbacks_retired && provider.feature_bound
            && provider.rejected == 0 && provider.evaluations != 0 && provider.requested_phases != 0) {
          // Only one retirement/recreation attempt without a subsequent
          // confirmed group. Repeated incomplete groups are not success or
          // a reason to reallocate the Streamline feature every frame.
          frayxel_recovery_pending_ = frayxel_recovery_attempted_ = true;
#if defined(NR_NEXUS_DEV_CONTROL)
          frayxel_recovery_result_ = E_PENDING;
          if (xefg_stage_timing::Enabled()) {
            TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelBindingQuarantine", TraceLoggingLevel(5),
                              TraceLoggingUInt64(frame.source_epoch, "Epoch"),
                              TraceLoggingUInt64(frame.source_sequence, "Sequence"),
                              TraceLoggingUInt32(actual.token, "Token"),
                              TraceLoggingUInt32(actual.presented, "Reported"),
                              TraceLoggingUInt32(provider.requested_phases, "RequestedPhases"),
                              TraceLoggingUInt32(provider.recorded_mask, "RecordedMask"),
                              TraceLoggingPointer(reader, "ConsumerFence"),
                              TraceLoggingUInt64(value, "ConsumerValue"),
                              TraceLoggingBool(actual.input_fence && actual.input_value, "StreamlineFence"));
          }
#endif
        }
        status_.gpu_memory_bytes = frayxel_->ImageBytes();
        if (!retired) status_.sdk_return_code = E_FAIL;
        if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
          // The borrowed command list may already have been submitted; only
          // the real B can be retried, never the same Frayxel history update.
          pending_ = {};
          frayxel_base_.Reset();
          frayxel_->Invalidate();
        }
      }
      if (xefg_ && slot.previous && slot.requested && SUCCEEDED(sealed)) {
        // The same queue tail protects both inputs. The earlier source's
        // original signal precedes the reads from this interpolation pair.
        slot.previous->fence_value = slot.fence_value;
      }
      if (result == DXGI_ERROR_WAS_STILL_DRAWING) return result;
      receipt->first_color_read_submitted = result == S_OK && actual.tagged && actual.enabled;
      if (receipt->first_color_read_submitted && SUCCEEDED(sealed)) {
        slot.input_motion.Accept();
      }
      if (xefg_) {
        previous_ = (receipt->first_color_read_submitted && SUCCEEDED(sealed) && actual.state_valid
            && actual.status == 0 && actual.result == sl::Result::eOk && !slot.model->failed ? &slot : nullptr);
      }
      next_slot_ = (next_slot_ + 1) % buffers_->slots.size();
      // A failed tail signal prevents reuse until Drain. It cannot undo
      // the already accepted group or authorize the caller to present it again.
      receipt->generation_scheduled = submission.interpolated;
      receipt->result = (receipt->generation_scheduled ? WindowResult::READY : WindowResult::WARMING);
      status_.enabled = receipt->generation_scheduled;
      if (status_.enabled && lv::ObserveWanted(lv::Reader::FG)) {
        if (frayxel_) {
          lv::PublishColorOnlyDx12(reinterpret_cast<uintptr_t>(device_.Get()), reinterpret_cast<uintptr_t>(this),
              frame.base.texture, frame.source_epoch, frame.source_sequence, actual.reset);
        } else {
          slot.layer_view.Accept(actual.reset);
        }
      }
      live_rate_.RecordFixed(status_.enabled && SUCCEEDED(sealed) && !frame.dynamic.enabled
                             && actual.result == sl::Result::eOk && actual.presented == frame.interpolations + 1);
      // Publish Tensor activity only with the current group's receipt.
      live_rate_.status.tensor_active = status_.enabled && xefg_ && slot.tensor_launches;
      if (status_.enabled) {
        status_.generated_dispatches += actual.presented - 1;
        status_.generated_callbacks += actual.presented - 1;
        if (output_evidence_ != nullptr) output_evidence_->Confirm(actual.presented);
      } else if (result == S_OK && std::string_view(actual.stage) == "slDLSSGSetOptions"
                 && (actual.activation_result == sl::Result::eErrorInvalidParameter
                     || actual.activation_result == sl::Result::eErrorFeatureNotSupported)) {
        live_rate_.Refuse(frame.interpolations + 1);
      }
      if (result == S_OK) {
        status_.last_source_epoch = frame.source_epoch;
        status_.last_source_sequence = frame.source_sequence;
        if (actual.enabled && SUCCEEDED(sealed)) session_->BeginFrame(frame.source_epoch, frame.source_sequence + 1);
      }
      pending_ = {};
    } else {
      previous_ = nullptr;
      live_rate_.RecordFixed(false);
      live_rate_.status.tensor_active = false;
    }
    PublishLiveRate();
    return result;
  }

  void Observe(HRESULT result) noexcept {
    status_.last_present_result = result;
    if (result != S_OK) status_.enabled = false;
    if (result == S_OK) {
      ++status_.accepted_app_presents;
      ++status_.base_callbacks;
    }
  }

  void Disable() noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (frayxel_ && xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "FrayxelWindowDisable", TraceLoggingLevel(5),
                        TraceLoggingBool(pending_.frame.enabled, "PreviouslyQueued"));
    }
#endif
    if (frayxel_) {
      frayxel_->End(nullptr, 0, false);
      frayxel_->Invalidate();
      frayxel_base_.Reset();
    }
    pending_ = {};
    previous_ = nullptr;
    live_rate_.RecordFixed(false);
    live_rate_.status.MatchSource(false, false);
    live_rate_.status.requested_phases = 0;
    PublishLiveRate();
    buffers_->previous_motion.Discard();
    for (auto& slot : buffers_->slots) {
      slot.input_motion.Discard();
    }
    status_.enabled = false;
    status_.last_source_epoch = status_.last_source_sequence = 0;
  }

  HRESULT Drain() noexcept {
    Disable();
    const auto stopped = session_->Disable();
    // A failed signal never extended fence_value_ through the last submit.
    const auto sealed = unfenced_ ? Seal(unfenced_, nullptr) : S_OK;
    auto drained = FAILED(sealed) ? sealed : Wait(fence_value_);
    if (SUCCEEDED(drained) && frayxel_ && !frayxel_->Drain()) drained = E_FAIL;
    status_.sdk_return_code = FAILED(stopped) ? stopped : drained;
    if (SUCCEEDED(drained)) {
      for (auto& slot : buffers_->slots) {
        slot.inputs.clear();
        slot.model.reset();
        slot.snapshots = {};
        slot.converted_hudless.Reset();
      }
      buffers_->hudless_pass.RetireBuffers();
      buffers_->model.reset();
    }
    return drained;
  }

  const WindowStatusDx12& Status() const noexcept { return status_; }

 private:
  WindowResult PrepareFrayxel(const WindowFrameDx12& source, WindowReceiptDx12* receipt, uint32_t multiplier,
                              DynamicOptions dynamic) noexcept {
    auto* base = source.complete_base ? source.complete_base : !source.ui ? source.final_color : nullptr;
    if (!base || multiplier <= 1 || multiplier - 1 > maximum_) return receipt->result = WindowResult::INVALID_INPUT;
    if ((source.producer_fence && (!source.producer_value || FAILED(queue_->Wait(source.producer_fence, source.producer_value))))
        || (!source.producer_fence && source.producer_value)) return receipt->result = WindowResult::FAILED;
    if (!frayxel_->Begin(source.source_epoch, source.source_sequence,
                         source.source_time_ns > 0 ? static_cast<uint64_t>(source.source_time_ns) : 0,
                         source.color_space, source.discontinuity, source.do_not_wait, 0,
                         (read_frayxel_hud_ ? read_frayxel_hud_() : frayxel::DEFAULT_HUD_PROTECTION))) return receipt->result;
    if (++present_id_ == 0) ++present_id_;
    const bool separate = source.ui && frayxel_->SetUiLayer(base, source.final_color, source.ui, source.color_state,
                                                             source.premultiplied_ui);
    frayxel_base_ = separate ? source.final_color : base;
    frayxel_base_state_ = source.color_state;
    session_->BeginFrame(source.source_epoch, source.source_sequence, false);
    session_->BeginSubmit(source.source_epoch, source.source_sequence);
    pending_.frame = {.base = {.texture = base, .state = source.color_state},
        .source_epoch = source.source_epoch, .source_sequence = source.source_sequence, .color_version = source.color_version,
        .present_id = present_id_, .interpolations = multiplier-1, .color_space = source.color_space,
        .enabled = true, .color_only = true, .dynamic = dynamic};
    pending_.frame.constants.resetHistory = source.discontinuity ? 1 : 0;
    pending_.dynamic_snapshot = true;
    pending_.phases = {.context = frayxel_.get(), .acquire = +[](void* ptr, const sl_output::PhaseRequest& req) noexcept {
      return static_cast<frayxel::Stream*>(ptr)->Acquire(req);
    }};
    ++status_.prepared_sources;
    return receipt->result = WindowResult::READY;
  }

  HRESULT Wait(uint64_t value) const noexcept {
    if (!value) return S_OK;
    const auto completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
    return completed >= value ? S_OK : fence_->SetEventOnCompletion(value, nullptr);
  }

  HRESULT Seal(sdk::GuideSlot* slot, WindowReceiptDx12* receipt) noexcept {
    const auto result = queue_->Signal(fence_.Get(), fence_value_ + 1);
    unfenced_ = FAILED(result) ? slot : nullptr;
    if (SUCCEEDED(result)) {
      slot->fence_value = ++fence_value_;
      static_cast<GuideSlot*>(slot)->layer_view.Signaled(slot->fence_value);
      if (receipt) {
        receipt->first_read_fence = fence_.Get();
        receipt->first_read_value = fence_value_;
      }
    } else {
      status_.sdk_return_code = result;
    }
    return result;
  }

  void PublishLiveRate() noexcept {
    if (read_rate_ == nullptr || !chain_) return;
    const auto status = live_rate_.status;
    if (published_rate_ && *published_rate_ == status) return;
    if (output_evidence_ != nullptr) output_evidence_->SetRate(status);
    if (chain_->SetPrivateData(LIVE_RATE_DXGI, sizeof(status), &status) == S_OK) published_rate_ = status;
  }

  std::shared_ptr<sl_output::Session> session_;
  guides::ResolveInputs resolve_;
  void* resolve_context_;
  uint32_t startup_multiplier_;
  WindowRead<uint32_t> read_rate_;
  std::shared_ptr<sl_output::Session::OutputEvidence> output_evidence_;
  std::shared_ptr<sdk::Runtime> xefg_;
  sdk::tensor::NativeInterface native_;
  std::shared_ptr<WindowLifecycle> lifecycle_;
  int frayxel_quality_ = -1;
  WindowRead<bool> read_frayxel_hud_;
  std::unique_ptr<frayxel::Stream> frayxel_;
  ComPtr<ID3D12Resource> frayxel_base_;
  D3D12_RESOURCE_STATES frayxel_base_state_ = D3D12_RESOURCE_STATE_PRESENT;
  uint32_t maximum_ = 0;
  bool frayxel_recovery_pending_ = false;
  bool frayxel_recovery_attempted_ = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool traced_failure_geometry_ = false;
  HRESULT frayxel_recovery_result_ = S_FALSE;
#endif
  LiveRate live_rate_;
  std::optional<LiveRateStatus> published_rate_;
  uint32_t present_id_ = 0;
  ComPtr<IDXGISwapChain4> chain_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> fence_;
  uint64_t fence_value_ = 0;
  size_t next_slot_ = 0;
  struct GuideBuffers {
    std::array<GuideSlot, 3> slots;
    std::shared_ptr<XeFgModel> model;
    sdk::GuideInputMotion previous_motion;
    standalone_xefg_camera::D3D12DeviceDepth processor;
    hdr::PassDx12 hudless_pass;
    ui::layer_view::CaptureDx12 layer_view;
  };
  std::unique_ptr<GuideBuffers> buffers_ = std::make_unique<GuideBuffers>();
  GuideSlot* previous_ = nullptr;
  sdk::GuideSlot* unfenced_ = nullptr;
  sl_output::Inputs pending_;
  WindowStatusDx12 status_;
};

inline constexpr WindowFunctionsDx12 Functions(CreateWindowDx12Fn create) {
  return {
      .create = create,
      .prepare = +[](void* owner, const WindowFrameDx12* frame, WindowReceiptDx12* receipt) noexcept {
        return static_cast<Window*>(owner)->Prepare(frame, receipt);
      },
      .disable = +[](void* owner) noexcept { static_cast<Window*>(owner)->Disable(); },
      .observe_present = +[](void* owner, HRESULT result) noexcept { static_cast<Window*>(owner)->Observe(result); },
      .begin_resize = +[](void* owner) noexcept { static_cast<Window*>(owner)->Drain(); },
      .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return WindowResult::READY; },
      .query = +[](void* owner, WindowStatusDx12* status) noexcept { *status = static_cast<Window*>(owner)->Status(); },
      .destroy = +[](void* owner) noexcept { delete static_cast<Window*>(owner); },
      .present = +[](void* owner, UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
        return static_cast<Window*>(owner)->Present(sync, flags, receipt);
      }};
}

}  // namespace renodx::addons::dlss5::temporal_backend::dlss_mfg
