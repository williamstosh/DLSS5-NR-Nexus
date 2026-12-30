/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "../fg_route_recommendation.hpp"
#include "dlss_mfg_live_rate.hpp"
#include "xefg_streamline_host.hpp"
#include "xefg_streamline_provider.hpp"

#if defined(NR_NEXUS_DEV_CONTROL)
#include <cmath>
#include <cstdio>

#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline {

struct DynamicControl {
  dlss_mfg::DynamicOptions options{};
  bool on_demand = false;
};

struct Inputs {
  Frame frame;
  std::span<const D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints{};
  PhaseSource phases{};
  bool dynamic_snapshot = false;
};

struct Submission {
  Receipt host;
  ProviderReceipt provider;
  bool interpolated = false;

  bool ConfirmedInterpolation(HRESULT result) const noexcept {
    // PresentEnd runs after the physical flip. A marker failure is still
    // reported, but cannot retract a complete, independently counted group.
    return result == S_OK && host.enabled && host.status == 0 && host.state_valid
        && (host.result == sl::Result::eOk || std::string_view(host.stage) == "PresentEnd")
        && host.presented == provider.requested_phases + 1 && provider.feature_bound && !provider.incomplete
        && provider.rejected == 0 && provider.disabled == 0 && provider.evaluations != 0
        && provider.recorded_mask == ((1u << provider.requested_phases) - 1u);
  }
};

// One physical writer serializes all submissions and disables the proxy
// before handing the HWND to a base-only receiver or resizing the chain.
class Session {
 public:
  virtual ~Session() = default;
  virtual HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                         const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept = 0;
  virtual bool Supports(const DXGI_SWAP_CHAIN_DESC1& description, DXGI_COLOR_SPACE_TYPE color_space,
                        uint32_t interpolations) const noexcept {
    return host.Supports(description, color_space, interpolations);
  }
  bool Unavailable() const noexcept { return unavailable_.load(std::memory_order_acquire) || host.ColorOnlyRejected(); }
  // The outgoing writer owns its queue and all provider inputs. A successful
  // SDK disable alone does not imply that those resources have retired.
  void ReportInputRetirement(bool drained) noexcept { inputs_retired_ = drained; }
  bool TakeInputRetirement() noexcept { return std::exchange(inputs_retired_, false); }
#if defined(NR_NEXUS_DEV_CONTROL)
  struct FailureEvidence {
    const char* reason = "";
    const char* stage = "";
    HRESULT present_result = E_PENDING;
    sl::Result activation_result = sl::Result::eOk;
    ProviderReceipt provider;
    uint32_t token = 0, presented = 0, status = 0;
    bool state_valid = false, reset = false;
    uint64_t input_value = 0;
  };
  FailureEvidence FirstFailure() const noexcept {
    std::lock_guard lock(failure_mutex_);
    return failure_;
  }
  void SetFailureLogger(sl::PFun_LogMessageCallback* logger) noexcept { failure_logger_ = logger; }
#endif

  struct OutputEvidence {
    uint64_t Generated() const noexcept { return submitted_.load(std::memory_order_relaxed) >> 4; }
    uint32_t Multiplier() const noexcept { return static_cast<uint32_t>(submitted_.load(std::memory_order_relaxed) & 15u); }
    uint32_t RejectedMultiplier() const noexcept { return rejected_.load(std::memory_order_relaxed); }
    void SetRejectedMultiplier(uint32_t multiplier) noexcept { rejected_.store(multiplier, std::memory_order_relaxed); }

    void SetRate(const dlss_mfg::LiveRateStatus& status) noexcept {
      std::lock_guard lock(rate_mutex_);
      rate_ = status;
    }

    dlss_mfg::LiveRateStatus Rate() const noexcept {
      std::lock_guard lock(rate_mutex_);
      if (rate_) return *rate_;
      return {.delivered = Multiplier(), .refused = RejectedMultiplier()};
    }

    void Confirm(uint32_t multiplier) noexcept {
      auto old = submitted_.load(std::memory_order_relaxed);
      // A Vulkan window retains the same evidence across physical writer
      // handoff; counting the confirmed group does not sample its request.
      do {
        const auto total = (old >> 4) + multiplier - 1;
        if (submitted_.compare_exchange_weak(old, (total << 4) | multiplier,
                                            std::memory_order_relaxed)) break;
      } while (true);
    }

   private:
    std::atomic_uint64_t submitted_{0};
    std::atomic_uint32_t rejected_{0};
    mutable std::mutex rate_mutex_;
    std::optional<dlss_mfg::LiveRateStatus> rate_;
  };

  void EnableLiveMultiplier(bool allowed, std::shared_ptr<OutputEvidence> evidence = {},
                            dlss_mfg::WindowRead<std::optional<uint32_t>> fixed_limit = nullptr) noexcept {
    output_evidence_ = std::move(evidence);
    fixed_limit_ = allowed ? fixed_limit : nullptr;
    live_multiplier_.store(allowed, std::memory_order_relaxed);
    rejected_interpolations_.store(0, std::memory_order_relaxed);
  }
  // Installed before the writer starts. A DRS setting is a staging hint,
  // never a substitute for the call issued by the NVIDIA runtime.
  void SetDynamicControl(dlss_mfg::WindowRead<dlss_mfg::DynamicOptions> read, bool driver_override) noexcept {
    read_dynamic_ = read;
    driver_override_.store(driver_override, std::memory_order_relaxed);
  }

  void SetImplicitRateReader(bool (*read)() noexcept, bool (*implicit_auto)() noexcept = nullptr) noexcept {
    implicit_rate_ = read;
    implicit_auto_ = implicit_auto;
  }

  DynamicControl CaptureDynamicControl() const noexcept {
    const auto requested = (read_dynamic_ ? read_dynamic_() : dlss_mfg::DynamicOptions{});
    const auto options = dlss_mfg::ResolveNativeDynamicIntent(requested, implicit_auto_ && implicit_auto_(),
        host.KnowsDynamicSupport() ? std::optional(host.SupportsDynamic()) : std::nullopt);
    return {.options = options, .on_demand = options.enabled || driver_override_.load(std::memory_order_relaxed)};
  }

  bool OnDemand() const noexcept { return CaptureDynamicControl().on_demand; }

  uint32_t ConfiguredMultiplier(uint32_t saved, uint32_t maximum_interpolations,
                                const DynamicControl* control = nullptr) const noexcept {
    // A driver Dynamic Max override also reduces the reported device limit.
    // Do not reject the writer because a dormant fixed fallback is higher.
    if (!maximum_interpolations || saved <= maximum_interpolations + 1) return saved;
    const bool on_demand = (control ? control->on_demand : OnDemand());
    return (on_demand || (implicit_rate_ && implicit_rate_()) ? maximum_interpolations + 1 : saved);
  }

  uint32_t SelectMultiplier(dlss_mfg::LiveRate& rate, uint32_t saved, uint32_t startup,
                            uint32_t maximum, const DynamicControl& control) const noexcept {
    return rate.Select(ConfiguredMultiplier(saved, maximum, &control), startup, maximum, control.options,
                       control.on_demand ? nullptr : fixed_limit_);
  }

  virtual uint32_t EarlyMultiplier(uint64_t epoch, uint64_t sequence, uint32_t configured_multiplier,
                                   dlss_mfg::DynamicOptions dynamic) noexcept {
    return host.EarlyMultiplier(epoch, sequence, configured_multiplier, dynamic);
  }

  Frame FrameForPresent(const Inputs* inputs) const noexcept {
    Frame frame = inputs ? inputs->frame : Frame{};
    // A prepared source keeps the same mode through admission, Present
    // and a busy retry. Producers without a snapshot still read live options.
    if (read_dynamic_ && !(inputs && inputs->dynamic_snapshot)) frame.dynamic = read_dynamic_();
    return frame;
  }

  void UpdateRate(dlss_mfg::LiveRateStatus* rate, const Submission& submission, HRESULT result,
                  uint32_t admitted_model_maximum = 5u) const noexcept {
    const auto& presentation = submission.host;
    const bool was_dynamic = rate->dynamic.enabled || rate->driver_override;
    rate->dynamic_supported = host.SupportsDynamic();
    rate->device_max_generated = static_cast<uint8_t>(
        fg_route_recommendation::StreamlineMaximumGenerated(host.MaximumInterpolations(), admitted_model_maximum));
    rate->dynamic_capability_known = host.KnowsDynamicSupport();
    rate->capability_mark = 0xd6;
    rate->dynamic = presentation.dynamic;
    rate->dynamic_refused = presentation.dynamic_refused;
    rate->driver_override = driver_override_.load(std::memory_order_relaxed);
    rate->requested_phases = submission.provider.requested_phases;
    rate->reflex_limit_us = presentation.reflex_limit_us;
    rate->reflex_limit_refused = presentation.reflex_limit_refused;
    rate->native_vrr_fps = presentation.native_vrr_fps;
    rate->driver_status_valid = presentation.driver.result == 0;
    rate->driver_dynamic = rate->driver_status_valid && presentation.driver.dynamic;
    rate->driver_maximum = presentation.driver_maximum;
    rate->driver_target_fps = presentation.driver_target_fps;
    rate->submitted = presentation.submitted;
    rate->startup_maximum = host.StartupMaximum();
    if (result == S_OK && submission.interpolated) {
      rate->delivered = presentation.presented;
    } else if (rate->dynamic.enabled || rate->driver_override) {
      const auto& recorded = submission.provider;
      const bool base = result == S_OK && presentation.enabled && presentation.state_valid && presentation.presented == 1
          && presentation.status == 0 && presentation.result == sl::Result::eOk && !host.ColorOnlyRejected()
          && recorded.evaluations == 0 && !recorded.incomplete && recorded.rejected == 0;
      rate->delivered = base ? 1u : 0u;
    } else if (was_dynamic) {
      rate->delivered = 0;
    }
  }

  uint32_t TakeRejectedInterpolations() noexcept { return rejected_interpolations_.exchange(0); }
  void PublishRejectedMultiplier(uint32_t multiplier) noexcept {
    if (output_evidence_ != nullptr) output_evidence_->SetRejectedMultiplier(multiplier);
  }

  HRESULT BeginFrame(uint64_t epoch, uint64_t sequence, bool before_input = true) noexcept {
    return Unavailable() ? S_FALSE : host.BeginFrame(epoch, sequence, before_input);
  }

  void BeginSubmit(uint64_t epoch, uint64_t sequence) noexcept {
    if (!Unavailable()) host.BeginSubmit(epoch, sequence);
  }

  HRESULT Disable() noexcept {
    return DisableForHandoff(false);
  }

  HRESULT DisableForHandoff(bool nonblocking) noexcept {
    const auto hr = host.Disable(nonblocking);
#if defined(NR_NEXUS_DEV_CONTROL)
    ReportLateCallback();
#endif
    if (FAILED(hr) && hr != DXGI_ERROR_WAS_STILL_DRAWING) {
#if defined(NR_NEXUS_DEV_CONTROL)
      CaptureFirstFailure({.reason = "Disable", .stage = host.LastStage(), .present_result = hr,
                           .activation_result = host.LastResult()}, {}, 0);
#endif
      unavailable_.store(true, std::memory_order_release);
    }
    return hr;
  }
  // The color producer calls this only after the recorded GPU inputs have
  // retired. Preserve quarantine until the runtime actually releases its
  // old NGX binding, even when slFreeResources returns success.
  HRESULT ReopenReleasedProvider() noexcept {
    const auto result = Disable();
    if (FAILED(result)) return result;
    if (!provider.BindingRetired() || host.ColorOnlyRejected()) return E_FAIL;
    unavailable_.store(false, std::memory_order_release);
    return S_OK;
  }

  virtual HRESULT Close() noexcept {
    const auto hr = host.Close();
#if defined(NR_NEXUS_DEV_CONTROL)
    ReportLateCallback();
#endif
    return hr;
  }

  virtual HRESULT Present(IDXGISwapChain4* chain, UINT interval, UINT flags, const Inputs* inputs,
                          std::span<ID3D12Resource* const> images, Submission* submission) noexcept {
    *submission = {};
    auto frame = FrameForPresent(inputs);
    const bool unavailable = Unavailable();
    ProviderBatch batch{.sequence = frame.source_sequence, .interpolations = frame.interpolations,
                        .state = D3D12_RESOURCE_STATE_COMMON, .reset = frame.constants.resetHistory != 0};
#if defined(NR_NEXUS_DEV_CONTROL)
    batch.epoch = frame.source_epoch;
#endif
    if (provider.NativeInference()) {
      if (!images.empty() || frame.color_only || (inputs && inputs->phases.acquire)) frame.enabled = false;
    } else if (inputs && inputs->phases.acquire) {
      if (!images.empty() || !inputs->footprints.empty()) frame.enabled = false;
      batch.phases = inputs->phases;
    } else if (images.size() != batch.interpolations || images.size() > batch.images.size()) {
      frame.enabled = false;
    } else {
      std::ranges::copy(images, batch.images.begin());
      if (frame.color_only) batch.footprints = inputs->footprints;
    }
    // Never enable NVIDIA inference for an unbound external batch.
    const bool requested = frame.enabled && !unavailable;
    const bool bound = requested && provider.Begin(batch);
    if (unavailable || (requested && !bound)) {
      // Preserve the VFG source until the writer has retired earlier reads.
      if (frame.color_only) frame.enabled = false;
      else frame = {};
    }
    auto& receipt = submission->host;
    const auto result = host.Present(chain, interval, flags, frame, &receipt);
    if (bound) submission->provider = EndProvider(receipt, result);
    const auto& recorded = submission->provider;
    if ((recorded.rate_changed || receipt.driver_maximum) && !receipt.dynamic.enabled) {
      driver_override_.store(true, std::memory_order_relaxed);
    }
    // The native model has no staged external images to protect from a late
    // callback. A missing phase invalidates this report, not future inference.
    if (!provider.NativeInference()) {
      CompleteProvider(requested, bound, recorded, receipt, result, batch.interpolations, frame.color_only);
#if defined(NR_NEXUS_DEV_CONTROL)
      ReportLateCallback();
#endif
    }
    submission->interpolated = !host.ColorOnlyRejected() && submission->ConfirmedInterpolation(result);
    if (output_evidence_ != nullptr) {
      if (submission->interpolated) output_evidence_->Confirm(receipt.presented);
      auto rate = output_evidence_->Rate();
      UpdateRate(&rate, *submission, result);
      output_evidence_->SetRate(rate);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      const auto q4096 = [](float value) -> int32_t {
        return std::isfinite(value) ? static_cast<int32_t>(std::round(std::clamp(
            4096.0 * value, static_cast<double>(INT32_MIN), static_cast<double>(INT32_MAX)))) : 0;
      };
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGStreamline", TraceLoggingLevel(5),
          TraceLoggingPointer(chain, "Output"), TraceLoggingUInt64(frame.source_epoch, "Epoch"),
          TraceLoggingUInt64(frame.source_sequence, "Sequence"), TraceLoggingUInt32(frame.present_id, "PresentId"),
          TraceLoggingUInt32(receipt.token, "Token"), TraceLoggingUInt32(receipt.status, "Status"),
          TraceLoggingBool(receipt.tagged, "Tagged"), TraceLoggingBool(receipt.enabled, "Enabled"),
          TraceLoggingBool(receipt.early_reflex, "EarlyReflex"),
          TraceLoggingInt64(receipt.sleep_begin_qpc, "SleepBeginQpc"),
          TraceLoggingInt64(receipt.sleep_end_qpc, "SleepEndQpc"),
          TraceLoggingInt64(receipt.submit_start_qpc, "SubmitStartQpc"),
          TraceLoggingInt64(receipt.present_begin_qpc, "ProxyPresentBeginQpc"),
          TraceLoggingInt64(receipt.present_end_qpc, "ProxyPresentEndQpc"),
          TraceLoggingBool(receipt.reset, "Reset"), TraceLoggingUInt32(receipt.presented, "Reported"),
          TraceLoggingInt32(static_cast<int32_t>(receipt.result), "SlResult"), TraceLoggingString(receipt.stage, "Stage"),
          TraceLoggingBool(provider.NativeInference(), "NativeDLSSG"),
          TraceLoggingBool(frame.color_only, "ColorOnly"),
          TraceLoggingInt32(q4096(receipt.guide_jitter.x), "GuideJitterX4096"),
          TraceLoggingInt32(q4096(receipt.guide_jitter.y), "GuideJitterY4096"),
          TraceLoggingBool(receipt.guide_motion_jittered, "GuideMotionJittered"),
          TraceLoggingBool(receipt.guide_clip_to_previous, "GuideClipToPrevious"),
          TraceLoggingInt32(q4096(receipt.guide_clip_8), "GuideClip8Q"),
          TraceLoggingBool(recorded.packed_output, "PackedOutput"),
          TraceLoggingUInt32(receipt.reflex_limit_us, "ReflexLimitUs"),
          TraceLoggingBool(receipt.reflex_limit_refused, "ReflexLimitRefused"),
          TraceLoggingInt32(receipt.driver.result, "DriverStatus"),
          TraceLoggingUInt32(receipt.driver.multiplier, "DriverMultiplier"),
          TraceLoggingUInt32(receipt.driver_maximum, "DriverMaximum"),
          TraceLoggingUInt32(host.StartupMaximum(), "StartupMaximum"),
          TraceLoggingUInt32(receipt.driver_target_fps, "DriverTargetFps"),
          TraceLoggingUInt64(receipt.submitted_token, "SubmittedToken"),
          TraceLoggingUInt8(receipt.submitted, "SubmittedMultiplier"),
          TraceLoggingBool(receipt.driver.dynamic, "DriverDynamic"),
          TraceLoggingUInt32(receipt.driver.interval_us, "DriverIntervalUs"),
          TraceLoggingUInt32(receipt.driver.target_us, "DriverTargetUs"),
          TraceLoggingBool(receipt.driver.driver_vsync, "DriverVSync"),
          TraceLoggingBool(receipt.vsync_supported, "VSyncSupported"),
          TraceLoggingUInt32(interval, "SourceSync"), TraceLoggingUInt32(flags, "SourceFlags"),
          TraceLoggingUInt32(receipt.proxy_interval, "ProxySync"), TraceLoggingUInt32(receipt.proxy_flags, "ProxyFlags"),
          TraceLoggingBool(receipt.driver.fullscreen_vrr, "DriverVRR"),
          TraceLoggingBool(receipt.driver.independent_flip, "DriverIFlip"),
          TraceLoggingBool(receipt.dynamic.enabled, "Dynamic"),
          TraceLoggingBool(receipt.dynamic_refused, "DynamicRefused"),
          TraceLoggingUInt32(receipt.dynamic.target_fps, "DynamicTarget"),
          TraceLoggingBool(host.SupportsDynamic(), "DynamicSupported"),
          TraceLoggingBool(driver_override_.load(std::memory_order_relaxed), "DriverOverride"),
          TraceLoggingUInt32(batch.interpolations, "ConfiguredPhases"),
          TraceLoggingBool(batch.phases.acquire != nullptr, "OnDemand"),
          TraceLoggingUInt32(recorded.requested_phases, "RequestedPhases"),
          TraceLoggingBool(recorded.feature_bound, "FeatureBound"), TraceLoggingUInt64(recorded.backbuffer_frame_id, "FrameId"),
          TraceLoggingBool(recorded.incomplete, "Incomplete"), TraceLoggingBool(recorded.callbacks_retired, "CallbacksRetired"),
          TraceLoggingBool(submission->interpolated, "Confirmed"),
          TraceLoggingUInt32(recorded.evaluations, "Evaluations"), TraceLoggingUInt32(recorded.recorded_mask, "RecordedMask"),
          TraceLoggingUInt32(recorded.rejected, "Rejected"), TraceLoggingUInt32(recorded.disabled, "Disabled"),
          TraceLoggingString(recorded.disabled_by, "DisabledBy"),
          TraceLoggingString(recorded.rejected_by, "RejectedBy"), TraceLoggingBool(recorded.callback_timeout, "CallbackTimeout"),
          TraceLoggingUInt32(recorded.received_mask, "ReceivedMask"), TraceLoggingUInt64(recorded.binding_generation, "BindingGeneration"),
          TraceLoggingUInt64(receipt.input_value, "InputFenceValue"), TraceLoggingHResult(result, "Result"));
    }
#endif
    return result;
  }

  Provider provider;
  Host host;

 protected:
  ProviderReceipt EndProvider(const Receipt& receipt, HRESULT result) noexcept {
    // End(1) expects zero Evaluate calls. Unexpected work still quarantines
    // the binding. Never turn a missing state or a successful zero into B.
    if (!receipt.enabled || receipt.EmptyRetry(result)) return provider.End(1);
    return provider.End(receipt.state_valid ? receipt.presented : 0);
  }

  // An incomplete binding can receive late Evaluate callbacks until its
  // real NGX Release. Stop generating on this session, but never replay an
  // accepted base or classify an ordinary reset / base-only group as a fault.
  void CompleteProvider(bool requested, bool bound, const ProviderReceipt& receipt,
                        const Receipt& presentation = {}, HRESULT result = E_PENDING,
                        uint32_t interpolations = 0, bool defer_release = false) noexcept {
    const bool refused_count = live_multiplier_.load(std::memory_order_relaxed) && bound && result == S_OK
        && interpolations != 0 && !presentation.enabled && std::string_view(presentation.stage) == "slDLSSGSetOptions"
        && (presentation.activation_result == sl::Result::eErrorInvalidParameter
            || presentation.activation_result == sl::Result::eErrorFeatureNotSupported)
        && !receipt.incomplete && receipt.rejected == 0 && receipt.evaluations == 0;
    if (refused_count) {
      // The rejected rate sent just B and retained no staged callback.
      // Let the managed writer request its last confirmed rate again.
      rejected_interpolations_.store(interpolations);
      return;
    }
    // A refused drain or enable can still present B with zero evaluations.
    // Only these calls decide activation. Busy tokens and invalid per-frame
    // guides can recover on the next source, as can a memory warning.
    const bool failed_activation = presentation.activation_result != sl::Result::eOk
                                   && presentation.activation_result != sl::Result::eWarnOutOfVRAM;
    if (!failed_activation && (!requested || bound) && receipt.rejected == 0
        && (!receipt.incomplete || receipt.callbacks_retired)) return;
#if defined(NR_NEXUS_DEV_CONTROL)
    CaptureFirstFailure({.reason = failed_activation ? "Activation" : !bound ? "BatchUnbound"
                                     : receipt.rejected ? (*receipt.rejected_by ? receipt.rejected_by : "Rejected") : "IncompleteBatch",
                         .stage = presentation.stage, .present_result = result,
                         .activation_result = presentation.activation_result, .provider = receipt,
                         .token = presentation.token, .presented = presentation.presented, .status = presentation.status,
                         .state_valid = presentation.state_valid, .reset = presentation.reset, .input_value = presentation.input_value},
                        presentation, interpolations);
#endif
    unavailable_.store(true, std::memory_order_release);
    // The VFG writer records the GPU read fences after Present returns.
    // It explicitly disables this session once those reads have retired.
    if (!defer_release) Disable();
  }

 private:
  dlss_mfg::WindowRead<dlss_mfg::DynamicOptions> read_dynamic_ = nullptr;
  bool (*implicit_rate_)() noexcept = nullptr;
  bool (*implicit_auto_)() noexcept = nullptr;
  dlss_mfg::WindowRead<std::optional<uint32_t>> fixed_limit_ = nullptr;
  std::atomic_bool driver_override_{false};
  std::atomic_bool unavailable_{false};
#if defined(NR_NEXUS_DEV_CONTROL)
  mutable std::mutex failure_mutex_;
  FailureEvidence failure_;
  sl::PFun_LogMessageCallback* failure_logger_ = nullptr;

  template <typename... Args>
  void ReportFailure(const char* format, Args... args) const noexcept {
    const auto last_error = GetLastError();
    char line[1024]{};
    const auto length = std::snprintf(line, sizeof(line), format, args...);
    if (length > 0 && static_cast<size_t>(length) < sizeof(line)) {
      try {
        failure_logger_(sl::LogType::eWarn, line);
      } catch (...) {
        // A diagnostic sink cannot interrupt the physical writer.
      }
    }
    SetLastError(last_error);
  }

  void ReportLateCallback() noexcept {
    if (!failure_logger_) return;
    if (const auto late = provider.TakeLateCallback()) {
      ReportFailure("late Evaluate without active batch qpc=%lld tid=%lu binding=%llu quarantined=%d last_closed_epoch=%llu last_closed_sequence=%llu",
                    late->qpc, late->tid, late->generation, late->quarantined, late->last_epoch, late->last_sequence);
    }
  }

  void CaptureFirstFailure(const FailureEvidence& evidence, const Receipt& actual, uint32_t configured) noexcept {
    {
      std::lock_guard lock(failure_mutex_);
      if (*failure_.reason) return;
      failure_ = evidence;
    }
    if (!failure_logger_) return;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const auto& p = evidence.provider;
    ReportFailure("first provider failure reason=%s stage=%s qpc=%lld epoch=%llu sequence=%llu binding=%llu "
                  "token=%u frame=%llu hr=0x%08lx sl=%d activation=%d enabled=%d state_valid=%d status=%u reset=%d "
                  "configured=%u reported=%u requested=%u evaluations=%u received=0x%x recorded=0x%x "
                  "disabled=%u disabled_by=%s rejected=%u rejected_by=%s bound=%d incomplete=%d retired=%d timeout=%d "
                  "input_fence_value=%llu proxy_begin_qpc=%lld proxy_end_qpc=%lld sync=%u flags=0x%x",
                  evidence.reason, evidence.stage, now.QuadPart, p.epoch, p.sequence, p.binding_generation,
                  evidence.token, p.backbuffer_frame_id, static_cast<ULONG>(evidence.present_result),
                  static_cast<int>(actual.result), static_cast<int>(evidence.activation_result), actual.enabled,
                  evidence.state_valid, evidence.status, evidence.reset, configured, evidence.presented,
                  p.requested_phases, p.evaluations, p.received_mask, p.recorded_mask, p.disabled,
                  *p.disabled_by ? p.disabled_by : "-", p.rejected, *p.rejected_by ? p.rejected_by : "-",
                  p.feature_bound, p.incomplete, p.callbacks_retired, p.callback_timeout, evidence.input_value,
                  actual.present_begin_qpc, actual.present_end_qpc, actual.proxy_interval, actual.proxy_flags);
  }
#endif
  std::atomic_bool live_multiplier_{false};
  std::atomic_uint32_t rejected_interpolations_{0};
  // Installed before starting a physical writer; preserved across its runtime rate changes.
  std::shared_ptr<OutputEvidence> output_evidence_;
  bool inputs_retired_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline
