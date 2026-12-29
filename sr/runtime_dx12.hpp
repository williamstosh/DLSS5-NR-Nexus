/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <utility>

#include <embed/scene_taa_copy.h>

#include "../bridge/scene_audit_dx12.hpp"
#include "../direct_call.hpp"
#include "../fg_frame.hpp"
#include "../submission_tracker.hpp"
#include "../ui/layer_view_capture_submission.hpp"
#include "../temporal/native_dlaa_session.hpp"
#include "frame_dx12.hpp"
#include "ngx_report.hpp"
#include "policy.hpp"

namespace renodx::addons::dlss5::sr {

namespace internal {

namespace nexus = renodx::addons::dlss5::internal;

static_assert(QualityFromDimensions(1920, 1080, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_DLAA);
static_assert(QualityFromDimensions(1280, 720, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_MaxQuality);
static_assert(QualityFromDimensions(1114, 626, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_Balanced);
static_assert(QualityFromDimensions(960, 540, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_MaxPerf);
static_assert(QualityFromDimensions(640, 360, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_UltraPerformance);

struct FeatureKeyDx12 {
  const void* device = nullptr;
  uint32_t fixed_width = 0, fixed_height = 0;
  uint32_t output_width = 0, output_height = 0;
  GameMode game_mode = GameMode::UNKNOWN;
  DXGI_FORMAT scene_output = DXGI_FORMAT_UNKNOWN;
  bool hdr = false, auto_exposure = false, motion_low_res = false, motion_jittered = false, depth_inverted = false;
  bool scene_taa = false;
  Settings settings;
  bool operator==(const FeatureKeyDx12&) const = default;
};

struct StreamDx12 {
  Source source = Source::NATIVE;
  uintptr_t context = 0;
  FeatureKeyDx12 key;
  std::shared_ptr<native_dlaa::SessionDx12> session;
  native_dlaa::ContextDx12* dlss = nullptr;
  // Same fence and replay lifetime as this stream's feature. The game's
  // sharpening output remains untouched until the private evaluation succeeds.
  Microsoft::WRL::ComPtr<ID3D12Resource> scene_result;
  // Only allocated for a typeless FSR motion image read as RG/RGBA SNORM.
  std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> scene_motion;
  ui::layer_view::CaptureDx12 layer_view;
  uint64_t binding = 0;
  std::shared_ptr<submission::RecordingStatus> creation;
  std::shared_ptr<submission::RecordingStatus> last_recording;
  bool recording = false;
  bool retired = false;
  bool reset = true;
  bool failed = false;
  int64_t prepare_delay_ns = 0;
  int64_t retry_after_ns = 0;
  const char* reason = nullptr;

  // Caller holds runtime_mutex. A game Shutdown can skip ReleaseFeature
  // and leave a later, unrelated feature at exactly the same address.
  uint64_t RegisteredTokenLocked() const {
    const auto* handle = dlss->feature;
    const auto found = nexus::create_contracts.find(handle);
    if (found == nexus::create_contracts.end() || found->second.sr_binding.source != source
        || !nexus::CreatedSrHandle(handle)) return 0;
    return found->second.sr_binding.token;
  }

  const char* Name() const {
    if (source == Source::TEMPORAL) return key.scene_taa ? "Scene Feed TAA" : "Scene Feed FSR2";
    return source == Source::FFX ? "FFX" : "XeSS";
  }

  DispatchResult Report(const char* message, std::optional<NVSDK_NGX_Result> result = {},
                        DispatchResult action = DispatchResult::BYPASS, HRESULT hresult = S_OK) {
    if (reason != message) {
      reason = message;
      const bool error = FAILED(hresult) || (result && NVSDK_NGX_FAILED(*result));
      nexus::Log(error ? reshade::log::level::warning : reshade::log::level::info,
          std::string("DLSS SR ") + Name() + ": " + message
              + (FAILED(hresult) ? " HRESULT=" + std::to_string(static_cast<uint32_t>(hresult))
                                 : result ? " SDK=" + std::to_string(static_cast<uint32_t>(*result)) : ""));
    }
    return action;
  }
};

// MFG Unlocker live_d3d12.cpp (EnsureCopierLocked, RecordConstantsLocked,
// PushConstantsLocked). Copyright (c) 2026 Michael Robles. MIT.
// Borrow the motion slot's existing recording and completion point. Never
// map a game's DEFAULT buffer or wait for a readback at its dispatch.
class TaaConstants12 {
  using Offer = scene_feed::taa_dx12::Offer;
  using Buffer = Microsoft::WRL::ComPtr<ID3D12Resource>;
  static constexpr UINT BLOCK = 4096;
  static constexpr UINT BYTES = BLOCK * std::tuple_size_v<decltype(Offer::unreadable)>;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> signature_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> program_;
  scene_feed::taa_dx12::Sampling history_;

  bool Prepare(ID3D12Device* device) {
    if (!signature_) {
      const D3D12_ROOT_PARAMETER inputs[]{
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV, .Descriptor = {0, 0}},
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {1, 0, 2}},
          {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV, .Descriptor = {0, 0}}};
      const D3D12_ROOT_SIGNATURE_DESC desc{.NumParameters = 3, .pParameters = inputs};
      Microsoft::WRL::ComPtr<ID3DBlob> blob;
      if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))
          || FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                IID_PPV_ARGS(&signature_)))) return false;
    }
    if (program_) return true;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC desc{.pRootSignature = signature_.Get(),
        .CS = {__scene_taa_copy.data(), __scene_taa_copy.size()}};
    return SUCCEEDED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&program_)));
  }

 public:
  struct Pending {
    Buffer storage, readback;
    Offer sample;
  };

  void Record(ID3D12Device* device, ID3D12GraphicsCommandList* list, Pending& result, const Offer& current) {
    if (!Prepare(device)) return;
    const auto allocate = [&](Buffer& target, D3D12_HEAP_TYPE type) {
      if (target) return true;
      const bool write = type == D3D12_HEAP_TYPE_DEFAULT;
      const D3D12_HEAP_PROPERTIES heap{.Type = type};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = BYTES, .Height = 1,
          .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
          .Flags = write ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE};
      return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
          write ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&target)));
    };
    if (!allocate(result.storage, D3D12_HEAP_TYPE_DEFAULT) || !allocate(result.readback, D3D12_HEAP_TYPE_READBACK)) return;
    list->SetComputeRootSignature(signature_.Get());
    list->SetPipelineState(program_.Get());
    list->SetComputeRootUnorderedAccessView(2, result.storage->GetGPUVirtualAddress());
    // Only retain layout and clocks. The application buffers and VAs are
    // borrowed for the command above, never dereferenced after this recording.
    result.sample = {.color = {.format = current.color.format}, .region = current.region,
                     .frame = current.frame, .generation = current.generation,
                     .shape = current.shape, .pipeline = current.pipeline, .shader_layout = current.shader_layout};
    const auto selected = history_.DeferredSource(current);
    for (UINT i = 0; i < current.unreadable.size(); ++i) {
      const auto& source = current.unreadable[i];
      if (!source.bytes || (selected && i != *selected)) continue;
      const UINT copy[]{source.bytes / 16, i * (BLOCK / 16)};
      list->SetComputeRootConstantBufferView(0, source.address);
      list->SetComputeRoot32BitConstants(1, 2, copy, 0);
      list->Dispatch((copy[0] + 63) / 64, 1, 1);
      result.sample.unreadable[i].bytes = source.bytes;
    }
    // Buffers promote from COMMON and decay after ExecuteCommandLists.
    const D3D12_RESOURCE_BARRIER leaving{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {result.storage.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE}};
    list->ResourceBarrier(1, &leaving);
    const UINT offset = (selected ? *selected * BLOCK : 0);
    const UINT bytes = (selected ? current.unreadable[*selected].bytes : BYTES);
    list->CopyBufferRegion(result.readback.Get(), offset, result.storage.Get(), offset, bytes);
  }

  void Complete(Pending& pending) {
    const D3D12_RANGE read{0, BYTES};
    void* data = nullptr;
    if (FAILED(pending.readback->Map(0, &read, &data))) return;
    struct Unmap {
      ID3D12Resource* buffer;
      ~Unmap() {
        const D3D12_RANGE written{};
        buffer->Unmap(0, &written);
      }
    } unmap{pending.readback.Get()};
    if (!data) return;
    auto& sample = pending.sample;
    history_.Observe(sample, sample.unreadable.size(), [&](size_t i, std::span<float> row) {
      const auto bytes = sample.unreadable[i].bytes;
      std::memcpy(row.data(), static_cast<const std::byte*>(data) + i * BLOCK, bytes);
      return bytes / sizeof(float);
    }, true);
  }

  auto Predict(const Offer& current) const noexcept { return history_.Predict(current); }
};

// The same upstream GPU verification and decoder as Carrier and DX12
// presentation. Here its descriptors and readback retire with the exact
// game recording instead of the Carrier queue's copy point.
struct TaaMotion12 {
  struct Slot {
    std::shared_ptr<submission::RecordingStatus> recording;
    uint64_t signal = 0;
    TaaConstants12::Pending constants;
  };
  static constexpr UINT SLOTS = 8;
  std::mutex mutex;
  std::array<Slot, SLOTS> slots;
  bridge::MotionAuditRing12<SLOTS> audit;
  TaaConstants12 constants;
  uintptr_t context = 0;
  uint64_t generation = 0, signal = 0;
  UINT width = 0, height = 0;
  bool retired = false;

  bool Idle() const {
    return std::ranges::all_of(slots, [](const Slot& slot) { return submission::ResourceReleasable(&slot); });
  }

  ID3D12Resource* Decode(ID3D12GraphicsCommandList* list, const scene_feed::taa_dx12::Offer& offer,
                          std::optional<::scene_feed::live_policy::JitterOffset>* prediction) {
    if (!nexus::queue_tracking_active.load(std::memory_order_relaxed)) return nullptr;
    nexus::ComputeStateEnvelope state(list);
    state.StopCapture();
    if (!state.CanInject()) return nullptr;
    renodx::utils::directx::NativeFromReShadeProxy(&list);
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return nullptr;
    const std::lock_guard lock(mutex);
    uint64_t completed = signal;
    for (auto& slot : slots) {
      if (!slot.signal) continue;
      if (!submission::ResourceReleasable(&slot)) {
        completed = (std::min)(completed, slot.signal - 1);
      } else if (slot.recording && !slot.recording->submitted.load(std::memory_order_acquire)) {
        // Its GPU costs and previous picture never existed.
        audit.Discontinuity();
        slot.recording.reset();
      }
    }
    UINT index = 0;
    while (index < SLOTS && slots[index].signal > completed) ++index;
    if (index == SLOTS) return nullptr;
    const bool learn = prediction && std::ranges::any_of(offer.unreadable,
        [](const auto& source) { return source.bytes != 0; });
    if (learn) {
      // The native tracker supplies completion. Retire only submitted
      // samples, in recording order, before recycling a slot.
      std::array<Slot*, SLOTS> ready{};
      UINT count = 0;
      for (auto& prior : slots) {
        if (prior.signal <= completed && prior.constants.sample.frame) ready[count++] = &prior;
      }
      auto pending = std::span(ready).first(count);
      std::ranges::sort(pending, {}, &Slot::signal);
      for (auto* prior : pending) {
        if (prior->recording && prior->recording->submitted.load(std::memory_order_acquire)) {
          nexus::GuardHook([&] { constants.Complete(prior->constants); });
        }
        prior->constants.sample.frame = 0;
      }
      *prediction = constants.Predict(offer);
    }
    auto& slot = slots[index];
    slot.constants.sample.frame = 0;
    submission::TrackUse(list, &slot, submission::UseKind::kProvider);
    slot.recording = submission::ObserveRecording(list);
    slot.signal = ++signal;
    const auto& view = offer.region;
    const auto pass = scene_feed::taa_dx12::graph::Mix(offer.pipeline, offer.shape);
    const auto key = offer.motion.allocation ? offer.motion.allocation : scene_feed::taa_dx12::Identity(offer.motion.resource);
    state.MarkInjectionCommandsRecorded();
    const nexus::InjectedCommandScope inside;
    if (learn) nexus::GuardHook([&] { constants.Record(device.Get(), list, slot.constants, offer); });
    audit.SetReadingLayout({.route = scene_feed::ReadingLayout::Route::TAA_DX12,
        .pass = offer.shape, .local_pass = pass,
        .depth = offer.depth.format,
        .same_grid = offer.depth.width == offer.motion.width && offer.depth.height == offer.motion.height,
        .offset = view.x || view.y, .source_layout = offer.shader_layout});
    audit.SetSourceView(offer.color.format, view.x, view.y, view.width, view.height);
    bridge::MotionAlternates12 inputs{.encoding = offer.motion_encoding};
    if (offer.phase) {
      inputs.phase = ::scene_feed::live_policy::JitterOffset{offer.jitter_x, offer.jitter_y};
    } else if (prediction) {
      inputs.phase = *prediction;
    }
    temporal_backend::SceneMotionDx12 camera;
    if (offer.motion_encoding.ObjectVelocity() && offer.clip_to_previous && offer.depth.resource
        && offer.depth.resource != offer.motion.resource && offer.depth.state != UINT_MAX) {
      std::ranges::copy(*offer.clip_to_previous, camera.camera);
      inputs.camera = &camera;
      inputs.depth = {.resource = offer.depth.resource, .format = offer.depth.format,
                      .width = view.width, .height = view.height, .state = offer.depth.state, .x = view.x, .y = view.y};
    }
    return audit.Record(device.Get(), list, offer.color.resource, offer.motion.resource, key,
                        offer.frame, offer.frame - 1, index, completed, slot.signal, view.width, view.height,
                        offer.color.state, offer.motion.state, offer.motion.format, offer.family, nullptr, &inputs);
  }
};

// Keep the SDK owner until the device's NR features have also retired. A
// game may destroy its upscaler while a previous list can still be replayed.
struct DevicesDx12 {
  struct Device {
    const void* identity;
    std::shared_ptr<native_dlaa::SessionDx12> session;
    std::weak_ptr<native_dlaa::SessionDx12> draining;
  };
  std::list<Device> sessions;
  std::list<StreamDx12> streams;
  std::list<std::shared_ptr<TaaMotion12>> taa_motion;
};
struct RegistryDx12 {
  std::shared_mutex mutex;
  // Destruction is explicit, after the host drain. A process detach under
  // loader lock must never run SessionDx12's asynchronous shutdown.
  DevicesDx12* devices = nullptr;

  void Collect(bool shutdown) {
    // MSVC allocates a sentinel for even an empty std::list. The ordinary
    // Present path should not pay for one when no stream is being retired.
    std::optional<std::list<StreamDx12>> pending;
    std::optional<std::list<std::shared_ptr<TaaMotion12>>> finished;
    {
      std::unique_lock lock(mutex);
      if (devices == nullptr) return;
      auto& pools = devices->taa_motion;
      for (auto it = pools.begin(); it != pools.end();) {
        auto current = it++;
        auto& pool = **current;
        if (shutdown || !scene_feed::Enabled() || pool.generation != scene_feed::Generation()) pool.retired = true;
        if (pool.retired && current->use_count() == 1 && (shutdown || pool.Idle())) {
          if (!finished) finished.emplace();
          finished->splice(finished->end(), pools, current);
        }
      }
      auto& streams = devices->streams;
      for (auto it = streams.begin(); it != streams.end();) {
        auto current = it++;
        if (shutdown || !enabled.load(std::memory_order_relaxed)
            || (current->source == Source::TEMPORAL && !scene_feed::Enabled())) current->retired = true;
        if (current->retired && !current->recording
            && (shutdown || submission::ResourceReleasable(current->dlss))) {
          if (!pending) pending.emplace();
          pending->splice(pending->end(), streams, current);
        }
      }
    }
    if (pending) {
      const ngx_serial::PresentTurn turn(true);
      if (turn.owns()) {
        for (auto it = pending->begin(); it != pending->end();) {
          auto current = it++;
          auto& stream = *current;
          if (stream.binding != 0) {
            // During Shutdown, source hooks may already be disarmed. Drop
            // only this translated generation before DirectCallScope frees
            // its own SDK handle, even if the same address was later reused.
            RuntimeLock lock(nexus::runtime_mutex);
            if (stream.RegisteredTokenLocked() == stream.binding) {
              nexus::ForgetSourceHandleLocked(stream.dlss->feature);
            } else {
              stream.dlss->feature = nullptr;
            }
            stream.binding = 0;
          }
          const auto status = native_dlaa::ContextDx12::Destroy(&stream.dlss);
          if (status.result != native_dlaa::Result::READY && status.result != native_dlaa::Result::BUSY) {
            stream.Report(status.reason, status.sdk);
          }
          if (status.RetirementComplete()) pending->erase(current);
        }
      }
    }
    std::unique_ptr<DevicesDx12> closed;
    if (shutdown || (pending && !pending->empty())) {
      std::unique_lock lock(mutex);
      if (pending) devices->streams.splice(devices->streams.end(), *pending);
      if (shutdown && devices->streams.empty()) closed.reset(std::exchange(devices, nullptr));
    }
  }
};

static RegistryDx12 registry;

}  // namespace internal

inline void CollectDx12() noexcept {
  const internal::nexus::CallbackScope callback;
  if (callback) internal::registry.Collect(false);
}

inline bool HasDeviceDx12(const void* identity) noexcept {
  auto& registry = internal::registry;
  std::shared_lock lock(registry.mutex);
  return registry.devices != nullptr && std::ranges::any_of(registry.devices->sessions, [identity](const auto& device) {
    return device.identity == identity;
  });
}

inline void RetireDx12(Source source, uintptr_t context) noexcept {
  const internal::nexus::CallbackScope callback;
  if (!callback) return;
  auto& registry = internal::registry;
  {
    std::unique_lock lock(registry.mutex);
    if (registry.devices == nullptr) return;
    if (source == Source::TEMPORAL) {
      for (auto& pool : registry.devices->taa_motion) {
        if (pool->context == context) pool->retired = true;
      }
    }
    for (auto& stream : registry.devices->streams) {
      if (stream.source == source && stream.context == context) stream.retired = true;
    }
  }
  registry.Collect(false);
}

// Called only after the add-on's callback drain, TeardownProof and NR release.
inline void ShutdownDx12() noexcept {
  internal::registry.Collect(true);
}

inline DispatchResult DispatchDx12(const FrameDx12& input) noexcept {
  namespace nexus = renodx::addons::dlss5::internal;
  using renodx::utils::directx::NativeFromReShadeProxy;
  using renodx::utils::directx::NativeIdentity;
  const auto settings = ReadSettings();
  if (!settings.enabled || input.source == Source::NATIVE || input.context == 0
      || SourceScope::current != nullptr || InsideDirectCall()) return DispatchResult::BYPASS;
  const nexus::CallbackScope callback;
  if (!callback) return DispatchResult::BYPASS;
  bool evaluating = false;
  try {
    auto frame = input;
    auto* commands = frame.command_list;
    if (!nexus::IsSupportedInjectionCommandList(commands) || !nexus::queue_tracking_active.load()) {
      return DispatchResult::BYPASS;
    }
    // Keep the game's exact interface. In particular, an NGX Core started
    // on ReShade's device binds proxy descriptor heaps, which only the
    // corresponding proxy list can translate for D3D12.
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device)))) return DispatchResult::BYPASS;
    const auto* identity = NativeIdentity(device.Get());
    if (identity == nullptr) return DispatchResult::BYPASS;
    if (nexus::teardown_pending.load(std::memory_order_acquire)) {
      RuntimeLock lock(nexus::runtime_mutex);
      if (nexus::NrWaitsForTeardown(commands)) return DispatchResult::BYPASS;
    }

    // Dynamic subrect changes reuse the feature. Only the game's actual
    // mode belongs in this key, never a queried or configured render ratio.
    const internal::FeatureKeyDx12 key{
        .device = device.Get(), .fixed_width = (frame.dynamic_resolution ? 0 : frame.render_width),
        .fixed_height = (frame.dynamic_resolution ? 0 : frame.render_height),
        .output_width = frame.output_width, .output_height = frame.output_height,
        .game_mode = frame.game_mode, .scene_output = frame.output_view,
        .hdr = frame.hdr, .auto_exposure = frame.auto_exposure,
        .motion_low_res = frame.motion_low_res, .motion_jittered = frame.motion_jittered,
        .depth_inverted = frame.depth_inverted, .scene_taa = frame.scene_taa, .settings = settings};
    auto& registry = internal::registry;
    internal::StreamDx12* stream = nullptr;
    {
      std::unique_lock lock(registry.mutex);
      if (registry.devices == nullptr) registry.devices = new internal::DevicesDx12;
      auto& devices = *registry.devices;
      for (auto& candidate : devices.streams) {
        if (candidate.retired || candidate.source != frame.source || candidate.context != frame.context) continue;
        if (candidate.recording) {
          candidate.retired = true;
          return DispatchResult::BYPASS;
        }
        if (candidate.key != key || (candidate.creation != nullptr && candidate.creation->closed.load()
                                     && !candidate.creation->submitted.load())) {
          candidate.retired = true;
          continue;
        }
        // Reject this generation after a real SDK failure. Calling the
        // original on later frames is safe; retry on a new feature key.
        if (candidate.failed) return DispatchResult::BYPASS;
        if (candidate.retry_after_ns != 0 && nexus::SteadyNowNs() < candidate.retry_after_ns) return DispatchResult::BYPASS;
        stream = &candidate;
        break;
      }
      if (stream == nullptr) {
        auto session = std::ranges::find_if(devices.sessions, [identity](const auto& entry) {
          return entry.identity == identity;
        });
        if (session != devices.sessions.end() && !session->session) {
          // The game's old Core was lost. Wait for retained recordings
          // and any independent DLAA owner before resolving it again.
          if (!session->draining.expired()) return DispatchResult::BYPASS;
          devices.sessions.erase(session);
          session = devices.sessions.end();
        }
        if (session == devices.sessions.end()) {
          auto owner = native_dlaa::SessionDx12::ForDevice(identity);
          if (!owner) return DispatchResult::BYPASS;
          session = devices.sessions.emplace(devices.sessions.end(), identity, std::move(owner));
        }
        stream = &devices.streams.emplace_back(internal::StreamDx12{
            .source = frame.source, .context = frame.context, .key = key, .session = session->session});
      }
      stream->recording = true;
    }
    struct Recording {
      internal::StreamDx12* stream;
      bool success = false;
      bool retire = false;
      ~Recording() {
        std::unique_lock lock(internal::registry.mutex);
        stream->reset = !success;
        if (retire) stream->retired = true;
        stream->recording = false;
      }
    } recording{stream};

    if (frame.render_width == 0 || frame.render_height == 0
        || frame.render_width > frame.output_width || frame.render_height > frame.output_height
        || !std::isfinite(frame.jitter_x) || !std::isfinite(frame.jitter_y)
        || !std::isfinite(frame.mv_scale_x) || frame.mv_scale_x == 0.f
        || !std::isfinite(frame.mv_scale_y) || frame.mv_scale_y == 0.f
        || !std::isfinite(frame.pre_exposure) || frame.pre_exposure <= 0.f
        || !std::isfinite(frame.exposure_scale) || frame.exposure_scale <= 0.f
        || !std::isfinite(frame.frame_time_ms) || frame.frame_time_ms < 0.f) {
      return stream->Report("invalid_input");
    }
    native_dlaa::Status status{.result = native_dlaa::Result::BUSY, .reason = "initializing"};
    auto* runtime = stream->session->Read(&status);
    if (runtime == nullptr) {
      if (!stream->session->Started() && fg::PinRuntimeCallback()) {
        HMODULE core = GetModuleHandleW(L"_nvngx.dll");
        if (core == nullptr) core = GetModuleHandleW(L"nvngx.dll");
        // A loaded Core can be used only if its real SR capability query
        // succeeds. CreateFeature must still accept this exact device/list.
        // A Nexus Streamline output opens the Core on the physical queue's
        // device. ReShade lists expect translated heaps, whereas that Core
        // binds native GPU handles. Use its matching list and resources below.
        auto* recording_device = device.Get();
        auto* underlying = recording_device;
        if (core != nullptr && NativeFromReShadeProxy(&underlying)
            && temporal_backend::standalone_xefg::streamline::Host::UsesNgxDevice(underlying)) {
          recording_device = underlying;
        }
        stream->session->Start({
            .device = recording_device, .game_core = core, .owns_device_startup = core == nullptr,
            .application_data = nexus::AddonDirectory(),
            .identify_device = +[](IUnknown* object) noexcept -> const void* { return NativeIdentity(object); },
            .may_initialize = +[] {
              return GetModuleHandleW(L"_nvngx.dll") == nullptr && GetModuleHandleW(L"nvngx.dll") == nullptr;
            }, .initialize_if_missing = true, .owned_log = &ReceiveNgxLog});
      }
      if (status.result == native_dlaa::Result::BUSY) {
        // Observe any Reset during asynchronous Core startup. Admission
        // still requires a complete restore target on the actual list.
        nexus::InstallCommandListStateHooks(commands);
        return stream->Report(status.reason);
      }
      return stream->Report(status.reason, status.sdk);
    }
    if (runtime->device_identity != identity) return stream->Report("wrong_device");
    // Estimated DLAA or Streamline can start NGX on the underlying
    // device first. In that case use the same list's native interface,
    // after checking it against the SDK's actual recording device.
    const bool native_recording = runtime->device.Get() != device.Get();
    if (native_recording && (!NativeFromReShadeProxy(&commands) || !runtime->CanRecord(commands))) {
      return stream->Report("different_command_device_interface");
    }

    const bool compute = commands->GetType() == D3D12_COMMAND_LIST_TYPE_COMPUTE;
    std::array<D3D12_RESOURCE_BARRIER, 6> barriers{};
    UINT count = 0;
    std::array<ID3D12Resource*, 6> resources{};
    size_t resource_count = 0;
    ID3D12Resource* typed_motion = nullptr;
    D3D12_BOX motion_box{};
    const auto bind = [&](ResourceDx12* input, uint32_t width, uint32_t height, bool output = false) {
      auto* resource = input->resource;
      if (resource == nullptr) return false;
      auto* native_resource = resource;
      NativeFromReShadeProxy(&native_resource);
      if (!runtime->Owns(resource) || std::ranges::find(resources, native_resource) != resources.end()) return false;
      if (native_recording) input->resource = resource = native_resource;
      resources[resource_count++] = native_resource;
      const auto description = resource->GetDesc();
      if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
          || description.SampleDesc.Count != 1 || description.DepthOrArraySize != 1
          || description.Width < uint64_t(input->x) + width || description.Height < uint64_t(input->y) + height
          || (output ? (description.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0
                     : (description.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0)) return false;
      auto target = output ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      // NGX gets the resource, not FSR's SRV. Preserve its signed interpretation
      // with a bit-exact copy within the same DXGI format family. One allocation
      // per used format covers dynamic subrects for the lifetime of the feature.
      if (frame.source == Source::TEMPORAL && input == &frame.motion
          && ((description.Format == DXGI_FORMAT_R16G16_TYPELESS && frame.motion_view == DXGI_FORMAT_R16G16_SNORM)
              || (description.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS
                  && frame.motion_view == DXGI_FORMAT_R16G16B16A16_SNORM))) {
        auto& scratch = stream->scene_motion[frame.motion_view == DXGI_FORMAT_R16G16_SNORM ? 0 : 1];
        if (!scratch && !nexus::CreateScratchTexture(runtime->device.Get(), frame.output_width, frame.output_height,
                frame.motion_view, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                scratch.GetAddressOf(), L"" NR_NEXUS_NAME " FSR2 signed motion")) return false;
        typed_motion = scratch.Get();
        motion_box = {input->x, input->y, 0, input->x + width, input->y + height, 1};
        target = D3D12_RESOURCE_STATE_COPY_SOURCE;
      }
      constexpr auto COMPUTE_STATES = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                                    | D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_COPY_DEST;
      if (input->state == UINT_MAX) return false;
      // A compute-readable texture can be shared with another reader.
      // Keep the full read mask instead of serializing a redundant transition.
      if (!output && frame.source == Source::TEMPORAL && (input->state & target)) return true;
      if (input->state != target) {
        if (compute && (input->state & ~COMPUTE_STATES) != 0) return false;
        const UINT subresource = frame.source == Source::TEMPORAL ? 0u : D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barriers[count++] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                             .Transition = {resource, subresource, input->state, target}};
      }
      return true;
    };
    if (!bind(&frame.color, frame.render_width, frame.render_height)
        || !bind(&frame.motion, (frame.motion_low_res ? frame.render_width : frame.output_width),
                 (frame.motion_low_res ? frame.render_height : frame.output_height))
        || !bind(&frame.depth, frame.render_width, frame.render_height)
        || !bind(&frame.output, frame.output_width, frame.output_height, true)
        || (frame.exposure.resource != nullptr
            && (frame.exposure.x != 0 || frame.exposure.y != 0 || !bind(&frame.exposure, 1, 1)))
        || (frame.bias.resource != nullptr && !bind(&frame.bias, frame.render_width, frame.render_height))) {
      return stream->Report("resource_or_region_mismatch");
    }

    const bool embedded = frame.source == Source::TEMPORAL;
    if (embedded && !stream->scene_result
        && !nexus::CreateScratchTexture(runtime->device.Get(), frame.output_width, frame.output_height,
                frame.output_view, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                stream->scene_result.GetAddressOf(), L"" NR_NEXUS_NAME " Scene Feed replacement")) {
      return stream->Report("scene_output_unavailable");
    }

    const SourceScope scope(frame.source, settings, frame.output.state, runtime->runtime_identity, frame.game_mode, nullptr, frame.size_owner);
    nexus::ComputeStateEnvelope state(frame.command_list);
    state.StopCapture();
    if (!state.CanInject()) return stream->Report("awaiting_command_list_reset");
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return stream->Report("ngx_busy");
    const auto check_borrow = [&](NVSDK_NGX_Result result) {
      if (runtime->initialized_here) return;
      if (result == NVSDK_NGX_Result_FAIL_UnableToInitializeFeature) {
        // After a game's Shutdown1 even parameter allocation and scratch
        // sizing can still succeed. A feature failure alone says nothing
        // about ownership, so ask the same Core under the same NGX turn.
        const DirectCallScope direct;
        NVSDK_NGX_Parameter* capability = nullptr;
        result = runtime->api.capabilities(&capability);
        if (capability != nullptr) {
          runtime->api.destroy_parameters(capability);
          return;
        }
        if (result == NVSDK_NGX_Result_FAIL_NotInitialized) stream->Report("borrowed_core_not_initialized", result);
      }
      if (result != NVSDK_NGX_Result_FAIL_NotInitialized) return;
      // Invalidate only this borrowed generation. Streams still own the
      // session until Collect proves GPU completion. The next generation
      // must pass the usual public capability query before any SDK Init.
      std::unique_lock lock(registry.mutex);
      for (auto& owner : registry.devices->sessions) {
        if (owner.session != stream->session) continue;
        owner.draining = owner.session;
        owner.session.reset();
        for (auto& candidate : registry.devices->streams) {
          if (candidate.session == stream->session) candidate.retired = true;
        }
        break;
      }
    };
    if (stream->dlss == nullptr) {
      bool hooked = false;
      {
        RuntimeLock lock(nexus::runtime_mutex);
        for (int slot = 0; slot < nexus::kMaxNgxSlots; ++slot) {
          const auto& real = nexus::ngx_slot_real[slot];
          if (nexus::ngx_slot_used[slot] && !nexus::ngx_slot_noncore[slot].load()
              && real.create != nullptr && real.evaluate != nullptr && real.release != nullptr) {
            hooked = true;
            break;
          }
        }
      }
      if (!hooked) return stream->Report("awaiting_ngx_hooks");
#if defined(NR_NEXUS_DEV_CONTROL)
      auto* native_commands = frame.command_list;
      auto* native_device = device.Get();
      const bool proxy_commands = NativeFromReShadeProxy(&native_commands);
      const bool proxy_device = NativeFromReShadeProxy(&native_device);
      std::ostringstream diagnostics;
      diagnostics << "DLSS SR Create source=" << stream->Name()
                  << " session=" << (runtime->initialized_here ? "owned" : "borrowed")
                  << " input_list=" << frame.command_list << " list_proxy=" << proxy_commands
                  << " recording_list=" << commands
                  << " input_device=" << device.Get() << " device_proxy=" << proxy_device
                  << " create_device=" << runtime->device.Get()
                  << " native_list=" << native_commands << " native_device=" << native_device
                  << " restore_list=" << state.command_list
                  << " shadow_proxy=" << nexus::cmd_hooks_on_reshade_proxy.load(std::memory_order_relaxed);
      nexus::Log(reshade::log::level::info, diagnostics.str());
#endif
      status = native_dlaa::ContextDx12::Create(runtime, {
          .width = frame.render_width, .height = frame.render_height, .hdr = frame.hdr,
          .depth_inverted = frame.depth_inverted, .motion_low_resolution = frame.motion_low_res,
          .motion_includes_jitter = frame.motion_jittered, .auto_exposure = frame.auto_exposure},
          &stream->dlss, native_dlaa::ContextDx12::ScratchAllocation::INLINE, [&](NVSDK_NGX_Parameter* params) {
            params->Set(NVSDK_NGX_Parameter_OutWidth, frame.output_width);
            params->Set(NVSDK_NGX_Parameter_OutHeight, frame.output_height);
            params->Set(NVSDK_NGX_Parameter_PerfQualityValue,
                        QualityFromDimensions(frame.render_width, frame.render_height, frame.output_width, frame.output_height));
            ApplySettings(params, ResolveFrameSettings(settings, frame));
          });
      if (status.result != native_dlaa::Result::READY) {
        check_borrow(status.sdk);
        // No commands were recorded. Retry recoverable allocation or
        // scratch failures on the existing NR feature retry schedule.
        if (status.result != native_dlaa::Result::BUSY) {
          stream->prepare_delay_ns = std::clamp(2 * stream->prepare_delay_ns,
                                                nexus::kFeatureRetryFirstNs, nexus::kFeatureRetryMaxNs);
          stream->retry_after_ns = nexus::SteadyNowNs() + stream->prepare_delay_ns;
        }
        return stream->Report(status.reason, status.sdk, DispatchResult::BYPASS, status.hresult);
      }
      stream->retry_after_ns = 0;
    }
    auto* dlss = stream->dlss;
    if (dlss->feature != nullptr) {
      RuntimeLock lock(nexus::runtime_mutex);
      if (stream->binding == 0 || stream->RegisteredTokenLocked() != stream->binding) {
        // The new owner may release its handle before our next Collect.
        // Disown the address now, before tracking a use or writing output.
        dlss->feature = nullptr;
        stream->binding = 0;
        recording.retire = true;
        return stream->Report("stale_feature_generation");
      }
    }
    submission::TrackUse(frame.command_list, dlss, submission::UseKind::kProvider);
    const auto current = submission::ObserveRecording(frame.command_list);
    if (dlss->feature == nullptr) {
      // The runtime may record commands even on a failed create. Retain the
      // scratch/parameters and restore the game's compute bindings either way.
      state.MarkInjectionCommandsRecorded();
      stream->creation = current;
      const nexus::NgxRuntimeCommandScope runtime_commands;
      status = dlss->RecordFeatureCreate(commands);
      if (status.result != native_dlaa::Result::READY) {
        check_borrow(status.sdk);
        stream->failed = true;
        return stream->Report(status.reason, status.sdk);
      }
      RuntimeLock lock(nexus::runtime_mutex);
      stream->binding = stream->RegisteredTokenLocked();
      if (stream->binding == 0) {
        stream->failed = true;
        return stream->Report("unobserved_ngx_create");
      }
    }
    const bool reset = frame.reset || stream->reset || (stream->last_recording != nullptr
        && stream->last_recording->closed.load() && !stream->last_recording->submitted.load());
    stream->last_recording = current;
    state.MarkInjectionCommandsRecorded();
    if (count != 0) commands->ResourceBarrier(count, barriers.data());
    auto* const evaluated = embedded ? stream->scene_result.Get() : frame.output.resource;
    if (frame.output.state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
      // There was no transition to order an earlier UAV clear or write.
      nexus::UavBarrier(commands, evaluated);
    }
    struct Restore {
      ID3D12GraphicsCommandList* commands;
      ID3D12Resource* output;
      D3D12_RESOURCE_BARRIER* barriers;
      UINT count;
      ~Restore() {
        nexus::UavBarrier(commands, output);
        for (UINT i = 0; i < count; ++i) {
          auto& transition = barriers[i].Transition;
          std::swap(transition.StateBefore, transition.StateAfter);
        }
        if (count != 0) commands->ResourceBarrier(count, barriers);
      }
    } restore{commands, evaluated, barriers.data(), count};
    if (typed_motion) {
      const nexus::InjectedCommandScope injected;
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      constexpr auto write = D3D12_RESOURCE_STATE_COPY_DEST;
      nexus::Transition(commands, typed_motion, read, write, 0);
      nexus::CopyMip0(commands, typed_motion, frame.motion.resource, &motion_box);
      nexus::Transition(commands, typed_motion, write, read, 0);
      frame.motion = {typed_motion, read};
    }
    evaluating = true;
    const auto result = dlss->EvaluateFeature({
        .commands = commands, .color = frame.color.resource, .motion = frame.motion.resource,
        .depth = frame.depth.resource, .output = evaluated, .exposure = frame.exposure.resource,
        .bias_current_color = frame.bias.resource, .color_x = frame.color.x, .color_y = frame.color.y,
        .motion_x = frame.motion.x, .motion_y = frame.motion.y, .depth_x = frame.depth.x, .depth_y = frame.depth.y,
        .output_x = frame.output.x, .output_y = frame.output.y, .bias_x = frame.bias.x, .bias_y = frame.bias.y,
        .motion_scale_x = frame.mv_scale_x, .motion_scale_y = frame.mv_scale_y,
        .jitter_x = frame.jitter_x, .jitter_y = frame.jitter_y,
        .pre_exposure = frame.pre_exposure, .exposure_scale = frame.exposure_scale, .delta_ms = frame.frame_time_ms},
        frame.render_width, frame.render_height, reset);
    if (NVSDK_NGX_FAILED(result)) {
      check_borrow(result);
      stream->failed = true;
      return stream->Report("evaluate_failed", result, DispatchResult::FAILED);
    }
    const auto accepted = stream->Report("evaluate_accepted", result, DispatchResult::SUCCESS);
    if (embedded) {
      // No call that can fail remains after committing the image. A failed
      // evaluation may have written to evaluated; the original still runs.
      const nexus::InjectedCommandScope injected;
      constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
      nexus::Transition(commands, evaluated, uav, D3D12_RESOURCE_STATE_COPY_SOURCE, 0);
      nexus::Transition(commands, frame.output.resource, uav, D3D12_RESOURCE_STATE_COPY_DEST, 0);
      nexus::CopyMip0(commands, frame.output.resource, evaluated);
      nexus::Transition(commands, frame.output.resource, D3D12_RESOURCE_STATE_COPY_DEST, uav, 0);
      nexus::Transition(commands, evaluated, D3D12_RESOURCE_STATE_COPY_SOURCE, uav, 0);
    }
    recording.success = true;
    namespace lv = ui::layer_view;
    if (lv::ObserveWanted(lv::Reader::SR)) {
      try {
        const uint32_t mw = frame.motion_low_res ? frame.render_width : frame.output_width;
        const uint32_t mh = frame.motion_low_res ? frame.render_height : frame.output_height;
        const auto plane = [](const ResourceDx12& resource, uint32_t w, uint32_t h, lv::Origin origin) {
          return lv::PlaneDetails{reinterpret_cast<uintptr_t>(resource.resource),
              resource.resource ? static_cast<uint32_t>(resource.resource->GetDesc().Format) : 0u,
              {.x = resource.x, .y = resource.y, .width = w, .height = h}, origin};
        };
        lv::Details details{.api = lv::Api::DX12, .consumer = lv::Reader::SR,
            .device = reinterpret_cast<uintptr_t>(runtime->device.Get()), .context = frame.context,
            .color = reinterpret_cast<uintptr_t>(frame.color.resource),
            .motion = plane(frame.motion, mw, mh, frame.source == Source::TEMPORAL ? lv::Origin::UNKNOWN : lv::Origin::GAME),
            .depth = plane(frame.depth, frame.render_width, frame.render_height,
                           frame.source == Source::TEMPORAL ? lv::Origin::DISCOVERED : lv::Origin::GAME),
            .motion_scale_x = frame.mv_scale_x, .motion_scale_y = frame.mv_scale_y,
            .jitter_x = frame.jitter_x, .jitter_y = frame.jitter_y, .jitter_known = true,
            .reset = reset, .depth_direction_known = true, .depth_near_one = frame.depth_inverted,
            .render_width = frame.render_width, .render_height = frame.render_height,
            .output_width = frame.output_width, .output_height = frame.output_height};
        lv::StampDetails(details);
        lv::PublishDetails(details);
        if (lv::Wanted(lv::Reader::SR)) {
          const nexus::InjectedCommandScope injected;
          // Capture the actual typed/rebased inputs (including typed_motion
          // above) while their successful SDK read state is still live.
          constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
          const auto actual_state = [read](const ResourceDx12& r) { return (r.state & read) ? r.state : read; };
          lv::Inputs view{.depth = details.depth.region, .motion = details.motion.region,
              .current = {.x = frame.color.x, .y = frame.color.y,
                          .width = frame.render_width, .height = frame.render_height},
              .motion_to_uv_x = frame.mv_scale_x / mw, .motion_to_uv_y = frame.mv_scale_y / mh,
              .depth_direction_known = true, .depth_near_one = frame.depth_inverted,
              .picture_encoding = frame.hdr ? lv::Encoding::SCRGB : lv::Encoding::SDR};
          lv::NativeBindingsDx12 actual{
              .depth = {frame.depth.resource, lv::FloatView(frame.depth.resource->GetDesc().Format, true)},
              .motion = {frame.motion.resource, lv::FloatView(frame.motion.resource->GetDesc().Format)},
              .current = {frame.color.resource, lv::FloatView(frame.color.resource->GetDesc().Format)}};
          auto [ready, retired] = lv::RecordingProof(current);
          stream->layer_view.Record(commands, details, view, actual,
              {actual_state(frame.depth), actual_state(frame.motion), actual_state(frame.color)},
              std::move(ready), std::move(retired));
        }
      } catch (...) {
        // The accepted output and original restoration remain authoritative.
      }
    }
    return accepted;
  } catch (...) {
    return (evaluating ? DispatchResult::FAILED : DispatchResult::BYPASS);
  }
}

}  // namespace renodx::addons::dlss5::sr
