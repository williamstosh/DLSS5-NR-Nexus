/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include "../temporal/scene_engine_runtime.hpp"
#include "depth_normalized_exports.hpp"
#include "identity.hpp"
#include "launcher.hpp"
#include "scene_legacy_types.hpp"

namespace renodx::addons::dlss5::bridge {

class DepthSend11;

class Producer {
  template <class T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  struct Export {
    OwnedHandle texture;
    OwnedHandle fence;
    ComPtr<ID3D11Texture2D> color11;
    ComPtr<ID3D11Fence> ready11;
    ComPtr<ID3D12Resource> color12;
    ComPtr<ID3D12Fence> ready12;
    uint64_t submitted = 0;

    uint64_t Completed() const {
      if (ready11) return ready11->GetCompletedValue();
      return ready12->GetCompletedValue();
    }
  };

  inline static std::atomic<uint64_t> next_generation{1};
  Route route_;
  std::array<Export, SLOT_COUNT> exports_;
  struct Capture {
    Frame frame;
    SceneLens lens;
    bool nothing_over = false;
    scene_feed::layer_rule::Sample layer;
  };
  std::array<Capture, 8> history_{};
  Frame current_;
  SourceInput input_;
  std::shared_ptr<Channel> channel_;
  std::shared_ptr<DepthSend11> depth11_, other_depth11_;
  using RecordDepth = DepthFrame (*)(std::shared_ptr<DepthSend11>&, const Channel&, uint32_t,
                                     ID3D11Device*, ID3D11DeviceContext*, const legacy::Relay11&, DepthDemand) noexcept;
  using RecordMotion = bool (*)(std::shared_ptr<DepthSend11>&, ID3D11DeviceContext*, ID3D11Texture2D*,
                                const legacy::Image&, ID3D11Texture2D*) noexcept;
  RecordDepth legacy_depth_ = nullptr;
  RecordMotion legacy_motion_ = nullptr;
  bool legacy_full_depth_ = false;
  scene_feed::engine::Cache motion_engine_;
  uintptr_t screen_owner_ = 0;
  SceneLens screen_lens_;
  bool screen_checked_ = false;
  ScenePlaneExports normalized_, other_depth_, hudless_;
  MotionFeedback feedback_;
  uint64_t direct_motion_ = 0;
  // Each format is allocated lazily, only when selected by the source.
  std::array<ScenePlaneExports, MOTION_FORMATS.size()> motion_planes_, other_motion_;
  ComPtr<ID3D11Device5> device11_;
  ComPtr<ID3D11Texture2D> resolved_;
  ComPtr<ID3D12Device> device12_;
  ComPtr<IDXGIAdapter3> adapter_;
  uint64_t next_value_ = 0;
  uint32_t next_slot_ = 0;
  uint32_t last11_ = SLOT_COUNT;
  DWORD retry_at_ = 0;
  ULONGLONG sample_at_ = 0;
  uint32_t failures_ = 0;
  HRESULT last_error_ = S_OK;
  using InitializeTuning = void (*)(SourceTuningControl&, Api);
  InitializeTuning init_tuning_ = nullptr;

  void Retire() {
    if (channel_) {
      channel_->Retire();
      channel_.reset();
    }
    depth11_.reset();
    other_depth11_.reset();
    feedback_ = {};
    direct_motion_ = 0;
    motion_engine_.Reset();
    normalized_ = {};
    other_depth_ = {};
    hudless_ = {};
    motion_planes_ = {};
    other_motion_ = {};
    exports_ = {};
    resolved_.Reset();
    device11_.Reset();
    device12_.Reset();
    adapter_.Reset();
    last11_ = SLOT_COUNT;
    route_.generation = 0;
  }

  bool Failed(HRESULT reason) {
    ReleaseScreen();
    last_error_ = reason;
    Retire();
    failures_ = (std::min)(failures_ + 1, 6u);
    retry_at_ = GetTickCount() + (250u << failures_);
    return false;
  }

  bool Prepare(ID3D11Device5* device11, ID3D12Device* device12, uint32_t width, uint32_t height, DXGI_FORMAT format) {
    if (!route_.source_window || !width || !height || !ValidColor(format, route_.color)) return false;
    if (channel_) {
      const auto& session = *channel_->session;
      if (session.status >= static_cast<LONG>(Status::STOPPING)) {
        // The watchdog is the only other writer of stop. The child can
        // already have replaced its timeout with a clean STOPPING report.
        if (WaitForSingleObject(channel_->stop.get(), 0) == WAIT_OBJECT_0) return Failed(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        return Failed(session.error ? session.error : E_ABORT);
      }
      if (session.presented > 30) failures_ = 0;
      if (width == route_.width && height == route_.height && format == route_.format
          && device11 == device11_.Get() && device12 == device12_.Get()) return true;
      Retire();
    }
    if (Channel::active.test(std::memory_order_acquire)) return false;
    if (failures_ && static_cast<LONG>(GetTickCount() - retry_at_) < 0) return false;

    route_.generation = next_generation.fetch_add(1, std::memory_order_relaxed);
    route_.width = route_.output_width = width;
    route_.height = route_.output_height = height;
    route_.format = format;
    route_.has_metadata = current_.hdr.kind == HdrMetadataKind::HDR10;
    route_.metadata = current_.hdr.value;
    HRESULT hr = S_OK;
    if (device11) {
      device11_ = device11;
      ComPtr<IDXGIDevice> dxgi;
      ComPtr<IDXGIAdapter> adapter;
      DXGI_ADAPTER_DESC desc{};
      if (FAILED(hr = device11_.As(&dxgi)) || FAILED(hr = dxgi->GetAdapter(&adapter))
          || FAILED(hr = adapter->GetDesc(&desc))) return Failed(hr);
      route_.luid = desc.AdapterLuid;
      adapter.As(&adapter_);
    } else {
      device12_ = device12;
      route_.luid = device12->GetAdapterLuid();
      ComPtr<IDXGIFactory4> factory;
      if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        factory->EnumAdapterByLuid(route_.luid, IID_PPV_ARGS(&adapter_));
      }
    }

    std::array<CaptureSlot, SLOT_COUNT> handles{};
    for (size_t i = 0; i < SLOT_COUNT; ++i) {
      auto& slot = exports_[i];
      HANDLE texture = nullptr;
      HANDLE fence = nullptr;
      if (device11) {
        D3D11_TEXTURE2D_DESC desc{
            .Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1, .Format = format,
            .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
            .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED,
        };
        ComPtr<IDXGIResource1> resource;
        if (FAILED(hr = device11->CreateTexture2D(&desc, nullptr, &slot.color11))
            || FAILED(hr = slot.color11.As(&resource))
            || FAILED(hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                        nullptr, &texture))) return Failed(hr);
        slot.texture.reset(texture);
        if (FAILED(hr = device11->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&slot.ready11)))
            || FAILED(hr = slot.ready11->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fence))) return Failed(hr);
      } else {
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
        const D3D12_RESOURCE_DESC desc{
            .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = width, .Height = height, .DepthOrArraySize = 1,
            .MipLevels = 1, .Format = format, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
            .Flags = route_.api == Api::OPENGL ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE,
        };
        if (FAILED(hr = device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc,
                                                          D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&slot.color12)))
            || FAILED(hr = device12->CreateSharedHandle(slot.color12.Get(), nullptr, GENERIC_ALL, nullptr, &texture))) {
          return Failed(hr);
        }
        slot.texture.reset(texture);
        if (FAILED(hr = device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&slot.ready12)))
            || FAILED(hr = device12->CreateSharedHandle(slot.ready12.Get(), nullptr, GENERIC_ALL, nullptr, &fence))) {
          return Failed(hr);
        }
      }
      slot.fence.reset(fence);
      handles[i] = {.texture_handle = texture, .ready_handle = fence};
    }
    channel_ = Channel::Open(route_, handles, [&](SourceTuningControl& control) {
      if (init_tuning_) init_tuning_(control, route_.api);
    });
    if (!channel_) return Failed(E_FAIL);
    InterlockedExchange64(&channel_->session->source_sequence, static_cast<LONG64>(current_.sequence));
    last_error_ = S_OK;
    return true;
  }

  bool Acquire(CaptureSlot* target) {
    auto& session = *channel_->session;
    InterlockedIncrement(&session.attempted);
    // Prefer a free slot. While inference or a present is in flight, replace
    // only an unclaimed frame whose producer has already finished writing.
    for (const auto from : {Owner::FREE, Owner::POSTED}) {
      for (uint32_t offset = 0; offset < SLOT_COUNT; ++offset) {
        const uint32_t index = (next_slot_ + offset) % SLOT_COUNT;
        auto& box = session.slots[index];
        if (!box.Claim(from, Owner::SOURCE)) continue;
        auto& slot = exports_[index];
        const auto completed = slot.Completed();
        if (completed == UINT64_MAX) return Failed(DXGI_ERROR_DEVICE_REMOVED);
        if (completed < slot.submitted) {
          box.Publish(from);
          continue;
        }
        if (from == Owner::POSTED) {
          InterlockedIncrement(&session.replaced);
        } else if (channel_->extra) {
          const auto report = std::exchange(channel_->extra[index].feedback, MotionFeedback{});
          if (report.sequence && session.RequestedScene()) {
            feedback_ = report;
            direct_motion_ = channel_->layouts ? channel_->layouts[index].direct_motion : 0;
          }
        }
        next_slot_ = (index + 1) % SLOT_COUNT;
        *target = {
            .texture = slot.color12.Get(), .ready = slot.ready12.Get(),
            .texture_handle = slot.texture.get(), .ready_handle = slot.fence.get(),
            .value = ++next_value_, .generation = route_.generation, .index = index,
        };
        return true;
      }
    }
    InterlockedIncrement(&session.busy);
    return false;
  }

 public:
  static SceneSupplement Facts(const legacy::Frame& fields, uint64_t sequence) noexcept {
    return {.reference = fields.reference ? fields.reference : sequence - 1,
            .other_depth_key = fields.alternate_depth.key, .other_motion_key = fields.alternate_motion.key,
            .other_reference = fields.reference ? fields.reference : sequence - 1,
            .other_width = fields.alternate_motion.width, .other_height = fields.alternate_motion.height,
            .other_motion_format = fields.alternate_motion.format,
            .reversed_known = fields.depth.reversed_known, .bottom_up = fields.depth.bottom_up,
            .other_reversed = fields.alternate_depth.reversed,
            .other_reversed_known = fields.alternate_depth.reversed_known,
            .other_bottom_up = fields.alternate_depth.bottom_up,
            .jitter_known = fields.jitter_known, .jitter_declared = fields.jitter_declared,
            .jitter_mixed = fields.jitter_mixed, .reset = fields.reset,
            .other_depth_width = fields.alternate_depth.width, .other_depth_height = fields.alternate_depth.height,
            .depth_key = fields.depth.key};
  }

  static void ApplyPhase(const legacy::Frame& fields, const Route& route, SceneFrame& scene) noexcept {
    if (!fields.jitter_known) return;
    scene.jitter_u = fields.jitter[0];
    scene.jitter_v = fields.jitter[1];
    scene.jitter_known = fields.raster_shifted ? 2 : 1;
    if (!scene.width || !scene.height) {
      scene.width = fields.width ? fields.width : route.width;
      scene.height = fields.height ? fields.height : route.height;
    }
  }

 private:
  bool Post(const CaptureSlot& target, int64_t source_qpc, const DepthFrame& depth = {},
            uint64_t depth_sequence = 0, const SceneFrame& scene = {}, const MotionCandidate& candidate = {},
            uint64_t hudless = 0, const SceneSample& other = {},
            uint64_t motion_layout = 0, uint64_t other_motion_layout = 0) {
    if (!channel_ || target.generation != route_.generation || target.index >= SLOT_COUNT) return false;
    auto& session = *channel_->session;
    auto& box = session.slots[target.index];
    if (box.owner != static_cast<LONG>(Owner::SOURCE) || target.value <= exports_[target.index].submitted) return false;
    exports_[target.index].submitted = target.value;
    Frame frame = current_;
    if (source_qpc > 0) {
      for (const auto& entry : history_) {
        const auto& sample = entry.frame;
        if (sample.source_qpc && sample.source_qpc <= source_qpc && sample.sequence > 0
            && (frame.source_qpc > source_qpc || sample.sequence > frame.sequence)) {
          frame = sample;
        }
      }
      if (frame.source_qpc > source_qpc) {
        // The capture outlived the input history. Acquire still checks the
        // submitted GPU value before this slot may be written again.
        box.Publish(Owner::FREE);
        return false;
      }
      frame.source_qpc = source_qpc;
      if (frame.input_qpc > source_qpc) {
        frame.input_qpc = 0;
        frame.input_ping = 0;
      }
    }
    // Direct capture uses the current frame; a relay must have submitted an
    // exact source sequence from its own completed color slot.
    const bool deliver = session.RequestedScene()
        && (!source_qpc || (depth_sequence && frame.sequence == depth_sequence));
    if (deliver) {
      frame.depth = depth;
      frame.scene = scene;
      frame.candidate = candidate;
      if ((candidate.texture || other.motion.texture) && session.RequestedMotion()) {
        const auto device = device12_ ? reinterpret_cast<uintptr_t>(device12_.Get()) : reinterpret_cast<uintptr_t>(device11_.Get());
        const auto engine = motion_engine_.Get(device, reinterpret_cast<HWND>(route_.source_window));
        frame.motion_family = static_cast<uint32_t>(engine.VerifiedFamily());
      }
    }
    frame.ready_value = target.value;
    frame.submitted_qpc = Counter();
    box.frame = frame;
    if (channel_->extra) channel_->extra[target.index] = {.other = deliver ? other : SceneSample{}};
    if (channel_->layouts) {
      auto& layout = channel_->layouts[target.index];
      layout.direct_motion = 0;
      layout.motion_layout = (deliver && candidate.texture ? motion_layout : 0);
      layout.other_motion_layout = (deliver && other.motion.texture ? other_motion_layout : 0);
    }
    session.lenses[target.index] = deliver ? history_[frame.sequence % history_.size()].lens : SceneLens{};
    const auto& recorded = history_[frame.sequence % history_.size()];
    const bool matched = recorded.frame.sequence == frame.sequence && (!source_qpc || recorded.frame.source_qpc == source_qpc);
    session.PublishHudless(target.index, deliver ? hudless : 0, recorded.nothing_over && matched);
    if (channel_->layouts) {
      channel_->layouts[target.index].layer = deliver && hudless && matched ? recorded.layer : scene_feed::layer_rule::Sample{};
    }
    box.Publish(Owner::POSTED);
    InterlockedIncrement(&session.submitted);
    InterlockedExchange(&session.source_us, static_cast<LONG>(
        (frame.submitted_qpc - current_.source_qpc) * 1000000 / session.route.frequency));
    SetEvent(channel_->wake.get());
    if (const auto now = GetTickCount64(); adapter_ && now >= sample_at_) {
      session.WriteBudget(SampleGpuMemory(adapter_.Get()));
      sample_at_ = now + 2000;
    }
    return true;
  }

 public:
  Producer() = default;
  void SetLegacyRecorders(RecordDepth depth, RecordMotion motion, bool full_depth) noexcept {
    legacy_full_depth_ = full_depth;
    legacy_depth_ = depth;
    legacy_motion_ = motion;
  }
  Producer(const Producer&) = delete;
  Producer& operator=(const Producer&) = delete;
  ~Producer() { Reset(); }

  void SetTuningInitializer(InitializeTuning init) noexcept { init_tuning_ = init; }

  template <class Apply>
  void ReceiveSourceTuning(Apply apply) noexcept {
    if (channel_) channel_->session->source_tuning.Receive(apply);
  }

  // A ResizeBuffers interval replaces the producer, but the same game
  // swap chain still owns the setting. Release on stop, displacement or
  // actual destruction, even if no further scene fields are requested.
  void ReleaseScreen(bool resizing = false) noexcept {
    const auto owner = std::exchange(screen_owner_, 0);
    if (owner && !resizing) scene_feed::engine::Release(owner);
  }

  scene_feed::engine::Family UpdateScreen(scene_feed::engine::ScreenFrame frame,
                                          const std::optional<scene_feed::engine::Result>& recognized) noexcept {
    const auto* session = State();
    if (!session || !session->presented) return scene_feed::engine::Family::eNone;
    frame.sequence = current_.sequence;
    frame.width = route_.width;
    frame.height = route_.height;
    frame.independent = true;
    const auto screen = session->RequestedScreen();
    frame.vectors = session->RequestedMotion();
    frame.sr = screen.Ratio() != 0;
    if (!frame.vectors && !frame.sr && !frame.scene) {
      // Also end a lease carried across ResizeBuffers before our first
      // successful request in the new session.
      if (screen_owner_ || !screen_checked_) scene_feed::engine::Present(frame);
      screen_owner_ = 0;
      screen_checked_ = true;
      return scene_feed::engine::Family::eNone;
    }
    frame.output_width = frame.sr ? screen.width : frame.width;
    frame.output_height = frame.sr ? screen.height : frame.height;
    frame.automatic = screen.Automatic();
    frame.ratio = screen.Ratio();
    frame.delivered = screen.Delivered();
    frame.d3d12 = route_.api == Api::D3D12;
    const auto device = device12_ ? reinterpret_cast<uintptr_t>(device12_.Get()) : reinterpret_cast<uintptr_t>(device11_.Get());
    const auto engine = recognized ? *recognized : motion_engine_.Get(device, frame.window);
    frame.engine = engine.id;
    frame.family = engine.VerifiedFamily();
    scene_feed::engine::ScreenState applied;
    screen_owner_ = scene_feed::engine::Present(frame, &applied) ? frame.owner : 0;
    screen_lens_ = SceneLens::From(applied.vertical_focal, applied.orthographic);
    screen_checked_ = true;
    return frame.family;
  }

  void Reset() {
    ReleaseScreen();
    screen_checked_ = false;
    input_.Detach();
    Retire();
    history_ = {};
    current_ = {};
    route_ = {};
    failures_ = 0;
  }

  void BeginFrame(HWND window, Api api, DXGI_COLOR_SPACE_TYPE color, HdrMetadata hdr = {}, bool depth = false,
                  int64_t source_qpc = 0, bool scene = false) {
    const auto now = source_qpc > 0 ? source_qpc : Counter();
    const uint32_t depth_enabled = SourceDepthApi(api) && depth;
    const auto scene_channel = scene ? Route::SCENE : 0u;
    if (route_.source_window != reinterpret_cast<uintptr_t>(window) || route_.api != api || route_.color != color
        || route_.depth_enabled != depth_enabled || route_.scene_channel != scene_channel) {
      Reset();
      route_.source_window = reinterpret_cast<uintptr_t>(window);
      route_.api = api;
      route_.color = color;
      route_.depth_enabled = depth_enabled;
      route_.scene_channel = scene_channel;
      input_.Attach(window);
    }
    if (!RequestedScene()) {
      feedback_ = {};
      direct_motion_ = 0;
      motion_engine_.Reset();
    }
    const auto observed = input_.Latest(now);
    current_ = {.sequence = current_.sequence + 1, .source_qpc = now, .input_qpc = observed.input_qpc,
                .input_ping = observed.input_ping, .hdr = hdr};
    if (channel_) InterlockedExchange64(&channel_->session->source_sequence, static_cast<LONG64>(current_.sequence));
    history_[current_.sequence % history_.size()] = {
        current_, screen_owner_ && RequestedScene() ? screen_lens_ : SceneLens{}};
  }

  const Session* State() const { return channel_ ? channel_->session.get() : nullptr; }
  DepthDemand RequestedDepth() const noexcept {
    if (!channel_) return DepthDemand::NONE;
    const auto request = channel_->session->RequestedDepth();
    return request == DepthDemand::AUTO && (legacy_full_depth_ || normalized_.FullPrecision()) ? DepthDemand::FLOAT32 : request;
  }
  MotionFeedback TakeMotionFeedback(uint64_t* direct_motion = nullptr) noexcept {
    if (direct_motion) *direct_motion = direct_motion_;
    direct_motion_ = 0;
    return std::exchange(feedback_, {});
  }
  uint64_t CurrentSequence() const noexcept { return current_.sequence; }
  bool RequestedMotion() const noexcept {
    return channel_ && channel_->session->RequestedMotion();
  }
  bool RequestedScene() const noexcept {
    return channel_ && channel_->session->RequestedScene();
  }
  // Snapshot the classification with the source frame. Delayed relays
  // must not borrow the overlay state of the frame now being recorded.
  void NothingOver(bool known, const scene_feed::layer_rule::Sample& layer = {}) noexcept {
    auto& recorded = history_[current_.sequence % history_.size()];
    const bool requested = RequestedHudless();
    recorded.nothing_over = known && requested;
    recorded.layer = requested ? layer : scene_feed::layer_rule::Sample{};
  }
  bool RequestedHudless() const noexcept {
    return channel_ && channel_->session->RequestedHudless();
  }
  bool RequestedHudlessRedraw() const noexcept {
    return channel_ && channel_->session->RequestedHudlessRedraw();
  }
  bool RequestedCamera() const noexcept {
    return channel_ && channel_->session->RequestedCamera();
  }
  bool RequestedRaster() const noexcept {
    return channel_ && channel_->session->RequestedRaster();
  }
  struct DepthTicket {
    uint64_t generation = 0, sequence = 0;
  };

  DepthTicket GetSceneTicket(int64_t qpc) const noexcept {
    if (qpc <= 0 || qpc != current_.source_qpc || !RequestedScene()) return {};
    return {.generation = route_.generation, .sequence = current_.sequence};
  }

  DepthTicket GetDepthTicket(int64_t qpc) const noexcept {
    return RequestedDepth() != DepthDemand::NONE ? GetSceneTicket(qpc) : DepthTicket{};
  }

  template <class Apply>
  void ReceiveFullscreen(Apply apply) noexcept {
    if (channel_) channel_->session->fullscreen.Receive(apply);
  }
  HRESULT Error() const { return last_error_; }

  bool LastSignal11(ID3D11Fence** fence, uint64_t* value) const {
    if (last11_ >= SLOT_COUNT || !fence || !value) return false;
    const auto& slot = exports_[last11_];
    *value = slot.submitted;
    return slot.ready11 && SUCCEEDED(slot.ready11.CopyTo(fence));
  }

  // A write-discard camera may become readable during the game's real
  // Present. Only publish it into the unclaimed slot of this same submission.
  bool CompleteCamera11(const SceneProjection& camera) const noexcept {
    if (!RequestedCamera() || last11_ >= SLOT_COUNT) return false;
    auto& box = channel_->session->slots[last11_];
    if (!box.Claim(Owner::POSTED, Owner::SOURCE)) return false;
    box.frame.depth.camera = camera;
    box.Publish(Owner::POSTED);
    SetEvent(channel_->wake.get());
    return true;
  }

  template <class WriteDepth = std::nullptr_t, class ReadCamera = std::nullptr_t>
  bool Submit11(ID3D11DeviceContext* immediate, ID3D11Texture2D* color, int64_t source_qpc = 0,
                WriteDepth write_depth = nullptr, DepthTicket delayed_depth = {}, ReadCamera read_camera = nullptr,
                ID3D11Texture2D* before_ui = nullptr, const legacy::Relay11* relay = nullptr,
                uint64_t attachment_key = 0) {
    if (!immediate || !color || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
    D3D11_TEXTURE2D_DESC desc{};
    color->GetDesc(&desc);
    if (desc.ArraySize != 1 || desc.MipLevels != 1) return false;
    ComPtr<ID3D11Device> device;
    immediate->GetDevice(&device);
    ComPtr<ID3D11Device5> modern;
    ComPtr<ID3D11DeviceContext4> commands;
    HRESULT hr = S_OK;
    if (FAILED(hr = device.As(&modern)) || FAILED(hr = immediate->QueryInterface(IID_PPV_ARGS(&commands)))) {
      last_error_ = hr;
      return false;
    }
    const auto format = ShareFormat(desc.Format);
    if (!Prepare(modern.Get(), nullptr, desc.Width, desc.Height, format)) return false;
    const bool srgb_resolve = desc.SampleDesc.Count > 1
        && (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    if (srgb_resolve && !resolved_) {
      const D3D11_TEXTURE2D_DESC typed{
          .Width = desc.Width, .Height = desc.Height, .MipLevels = 1, .ArraySize = 1, .Format = desc.Format,
          .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET,
      };
      if (FAILED(hr = modern->CreateTexture2D(&typed, nullptr, &resolved_))) return Failed(hr);
    }
    CaptureSlot target;
    if (!Acquire(&target)) return false;
    auto& slot = exports_[target.index];
    ComPtr<ID3D11Predicate> condition;
    BOOL expected = FALSE;
    immediate->GetPredication(&condition, &expected);
    if (condition) immediate->SetPredication(nullptr, FALSE);
    if (srgb_resolve) {
      immediate->ResolveSubresource(resolved_.Get(), 0, color, 0, desc.Format);
      immediate->CopyResource(slot.color11.Get(), resolved_.Get());
    } else if (desc.SampleDesc.Count > 1) {
      immediate->ResolveSubresource(slot.color11.Get(), 0, color, 0, format);
    } else {
      immediate->CopyResource(slot.color11.Get(), color);
    }
    DepthFrame depth;
    SceneFrame scene;
    MotionCandidate motion;
    // A delayed color has an exact ticket from the producer that recorded
    // these surfaces. Prepare can replace the session in the meantime.
    const auto& captured = history_[delayed_depth.sequence % history_.size()].frame;
    const bool same_frame = !source_qpc || (delayed_depth.sequence && captured.sequence == delayed_depth.sequence
        && captured.source_qpc == source_qpc && delayed_depth.generation == route_.generation);
    const auto demand = RequestedDepth();
    const bool has_scene = same_frame && relay && RequestedScene();
    const auto sequence = source_qpc ? delayed_depth.sequence : current_.sequence;
    SceneSample other;
    uint64_t motion_layout = 0, other_motion_layout = 0;
    auto& facts = other.facts;
    if (has_scene) facts = Facts(relay->fields, sequence);
    // Each depth slot keeps its own shared handle across changes of source.
    // The event collector and scene graph can refer to the very same plane.
    const auto record = [&](bool secondary, const legacy::Image* image, ID3D11Texture2D* texture,
                            bool normalized = false) {
      auto& writer = secondary ? other_depth11_ : depth11_;
      auto& plane = secondary ? other_depth_ : normalized_;
      auto& output = secondary ? other.depth : depth;
      if (output.texture || (secondary && !channel_->extra)) return;
      SceneFrame alternate;
      if (!image) {
        if constexpr (!std::is_same_v<WriteDepth, std::nullptr_t>) {
          if (same_frame && (writer || demand != DepthDemand::NONE || RequestedMotion())) {
            output = write_depth(writer, *channel_, target.index, device.Get(), demand, secondary ? alternate : scene,
                                 !secondary && channel_->extra ? &other : nullptr);
          }
        }
      } else if (texture && demand != DepthDemand::NONE) {
        if (normalized && (route_.api != Api::D3D9 || !legacy_depth_)) {
          output = plane.Copy11(*channel_, target.index, device.Get(), immediate, texture,
                                image->format, image->key, image->reversed);
        } else if (legacy_depth_) {
          legacy::Relay11 conversion;
          conversion.fields.depth = *image;
          conversion.depth = texture;
          conversion.normalized_depth = normalized;
          output = legacy_depth_(writer, *channel_, target.index, device.Get(), immediate, conversion, demand);
        }
      }
      if (!output.texture) return;
      const auto key = image ? image->key : attachment_key ? attachment_key : output.resource_generation;
      const auto width = image && image->width && !normalized ? image->width : route_.width;
      const auto height = image && image->height && !normalized ? image->height : route_.height;
      if (secondary) {
        facts.other_depth_key = key;
        facts.other_depth_width = width;
        facts.other_depth_height = height;
        facts.other_reversed = output.reversed != 0;
        facts.other_reversed_known = !image || image->reversed_known;
        facts.other_bottom_up = image && image->bottom_up;
      } else {
        facts.depth_key = key;
        facts.reversed_known = !image || image->reversed_known;
        facts.bottom_up = image && image->bottom_up;
        if (image && !normalized) {
          scene.has_depth = 1;
          scene.width = width;
          scene.height = height;
        }
      }
    };
    if (!has_scene) {
      record(false, nullptr, nullptr);
    } else {
      const auto& fields = relay->fields;
      facts.depth_key = facts.other_depth_key = 0;
      const bool graph_first = relay->depth && (fields.linked_depth || !attachment_key
          || attachment_key == fields.alternate_depth.key);
      if (graph_first) record(false, &fields.depth, relay->depth, relay->normalized_depth);
      if (!depth.texture || (attachment_key && attachment_key != facts.depth_key && !relay->alternate_depth)) {
        record(depth.texture != 0, nullptr, nullptr);
      }
      if (!graph_first && relay->depth && fields.depth.key != facts.depth_key) {
        record(depth.texture != 0, &fields.depth, relay->depth, relay->normalized_depth);
      }
      if (relay->alternate_depth && fields.alternate_depth.key != facts.depth_key) {
        record(depth.texture != 0, &fields.alternate_depth, relay->alternate_depth, relay->alternate_normalized_depth);
      }
      const auto copy_motion = [&](auto& planes, ID3D11Texture2D* texture, const legacy::Image& image) {
        if (!texture || !RequestedMotion() || !MotionFormat(image.format)) return MotionCandidate{};
        return planes[MotionFormatIndex(image.format)].CopyMotion11(
            *channel_, target.index, device.Get(), immediate, texture, image, facts.reference,
            planes[MotionFormatIndex(DXGI_FORMAT_R16G16_FLOAT)], [&](ID3D11Texture2D* output) {
              return legacy_motion_ && legacy_motion_(depth11_, immediate, texture, image, output);
            });
      };
      motion = copy_motion(motion_planes_, relay->motion, fields.motion);
      motion_layout = fields.motion_layout;
      if (relay->alternate_motion && (!motion.texture || motion.key != fields.alternate_motion.key)) {
        if (!motion.texture) {
          motion = copy_motion(motion_planes_, relay->alternate_motion, fields.alternate_motion);
          motion_layout = fields.alternate_motion_layout;
        } else if (channel_->extra) {
          other.motion = copy_motion(other_motion_, relay->alternate_motion, fields.alternate_motion);
          other_motion_layout = fields.alternate_motion_layout;
        }
      }
      facts.other_motion_key = other.motion.key;
      if (relay->before_ui) before_ui = relay->before_ui;
      if (!depth.camera) depth.camera = fields.camera ? fields.camera : other.depth.camera;
      ApplyPhase(fields, route_, scene);
    }
    if (scene.reference) facts.reference = scene.reference;
    if (scene.jitter_known) facts.jitter_known = true;
    // One producer, one acquired color slot, one signal for every field.
    const auto hudless = before_ui && same_frame
        ? hudless_.CopyHudless11(*channel_, target.index, device.Get(), immediate, before_ui,
                                 srgb_resolve ? resolved_.Get() : nullptr) : 0;
    if (condition) immediate->SetPredication(condition.Get(), expected);
    if (FAILED(hr = commands->Signal(slot.ready11.Get(), target.value))) return Failed(hr);
    immediate->Flush();
    last11_ = target.index;
    if constexpr (!std::is_same_v<ReadCamera, std::nullptr_t>) {
      if (depth.texture && !depth.camera) read_camera(depth.camera);
    }
    return Post(target, source_qpc, depth, delayed_depth.sequence, scene, motion, hudless, other,
                motion_layout, other_motion_layout);
  }

  bool SubmitLegacy11(ID3D11DeviceContext* immediate, ID3D11Texture2D* color, int64_t source_qpc,
                      const legacy::Relay11& relay) {
    return Submit11(immediate, color, source_qpc, nullptr, {relay.generation, relay.sequence}, nullptr, nullptr, &relay);
  }

  template <class Ready>
  bool Submit9(ID3D11DeviceContext* immediate, ID3D11Texture2D* color, int64_t source_qpc, const Ready& depth,
               const legacy::Relay11& relay = {}) {
    const bool paired = route_.api == Api::D3D9 && source_qpc && depth.source_qpc == source_qpc
        && depth.sequence && depth.route_generation;
    const DepthTicket ticket = paired ? DepthTicket{depth.route_generation, depth.sequence}
                                      : DepthTicket{relay.generation, relay.sequence};
    const auto key = paired && depth.texture ? (depth.graph_key ? depth.graph_key : depth.generation) : 0;
    return Submit11(immediate, color, source_qpc, [&](auto& writer, const Channel& channel, uint32_t index,
                                                      ID3D11Device* device, DepthDemand demand, SceneFrame&,
                                                      SceneSample*) -> DepthFrame {
      if (!paired || demand == DepthDemand::NONE) return {};
      // The delayed INTZ result and a graph-selected float surface must
      // share one handle per slot, including across a precision upgrade.
      legacy::Relay11 converted;
      converted.depth = depth.texture;
      converted.normalized_depth = true;
      converted.fields.depth = {.key = depth.generation, .format = depth.format, .reversed = depth.reversed};
      auto& plane = &writer == &depth11_ ? normalized_ : other_depth_;
      auto frame = legacy_depth_ ? legacy_depth_(writer, channel, index, device, immediate, converted, demand)
                                 : plane.Copy11(channel, index, device, immediate, depth.texture, depth.format,
                                                      depth.generation, depth.reversed);
      if (frame.texture && depth.camera) frame.camera = SceneProjection::From(*depth.camera);
      if (frame.texture) frame.before_clear = depth.before_clear;
      return frame;
    }, ticket, nullptr, nullptr, &relay, key);
  }

  bool Acquire12(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, CaptureSlot* slot) {
    return device && slot && Prepare(nullptr, device, width, height, ShareFormat(format)) && Acquire(slot);
  }

  void Cancel12(const CaptureSlot& slot) {
    if (channel_ && route_.generation == slot.generation && slot.index < SLOT_COUNT && slot.value == next_value_) {
      channel_->session->slots[slot.index].Claim(Owner::SOURCE, Owner::FREE);
    }
  }

  ScenePlaneExports::External Depth12(const CaptureSlot& slot, UINT mode, bool alternate = false) noexcept {
    const auto demand = RequestedDepth();
    if (!channel_ || (route_.api != Api::OPENGL && route_.api != Api::VULKAN)
        || !device12_ || slot.generation != route_.generation
        || slot.index >= SLOT_COUNT || slot.value != next_value_ || mode < 1 || mode > 2 || demand == DepthDemand::NONE
        || channel_->session->slots[slot.index].owner != static_cast<LONG>(Owner::SOURCE)) return {};
    const bool full = mode == 2 || demand == DepthDemand::FLOAT32;
    if (alternate) return other_depth_.Get12(*channel_, device12_.Get(), slot.index, full);
    return normalized_.Get12(*channel_, device12_.Get(), slot.index, full);
  }

  ScenePlaneExports::External Motion12(const CaptureSlot& slot, DXGI_FORMAT format, bool alternate = false) noexcept {
    if (!RequestedMotion() || (route_.api != Api::VULKAN && route_.api != Api::OPENGL) || !MotionFormat(format)
        || !device12_ || slot.generation != route_.generation || slot.index >= SLOT_COUNT || slot.value != next_value_
        || channel_->session->slots[slot.index].owner != static_cast<LONG>(Owner::SOURCE)) return {};
    auto& planes = alternate ? other_motion_ : motion_planes_;
    return planes[MotionFormatIndex(format)].Get12(*channel_, device12_.Get(), slot.index, format);
  }

  ScenePlaneExports::External Hudless12(const CaptureSlot& slot) noexcept {
    if (!RequestedHudless() || route_.api != Api::OPENGL || !device12_ || slot.generation != route_.generation
        || slot.index >= SLOT_COUNT || slot.value != next_value_
        || channel_->session->slots[slot.index].owner != static_cast<LONG>(Owner::SOURCE)) return {};
    return hudless_.Get12(*channel_, device12_.Get(), slot.index, route_.format);
  }

  SceneSample Other(const CaptureSlot& slot, SceneSupplement facts) const noexcept {
    SceneSample sample{.facts = facts};
    if (!channel_->extra) return sample;
    if (facts.other_depth_key) {
      sample.depth = other_depth_.Frame12(slot.index, facts.other_depth_key, facts.other_reversed);
    }
    const auto plane = MotionFormatIndex(facts.other_motion_format);
    if (facts.other_motion_key && plane < other_motion_.size()) {
      sample.motion = other_motion_[plane].Candidate12(slot.index, facts.other_motion_key,
          facts.other_reference ? facts.other_reference : current_.sequence - 1, facts.other_width, facts.other_height);
    }
    return sample;
  }

  bool PublishLegacy12(const CaptureSlot& slot, uint64_t source_generation, bool reversed, const legacy::Frame& fields) {
    const auto& image = fields.motion;
    const auto plane = MotionFormatIndex(image.format);
    const auto reference = fields.reference ? fields.reference : current_.sequence - 1;
    const auto motion = image && plane < motion_planes_.size()
        ? motion_planes_[plane].Candidate12(slot.index, image.key, reference, image.width, image.height)
        : MotionCandidate{};
    SceneFrame scene;
    ApplyPhase(fields, route_, scene);
    auto facts = Facts(fields, current_.sequence);
    if (!fields.alternate_motion) facts.other_motion_key = 0;
    if (!fields.alternate_depth) facts.other_depth_key = 0;
    return Post(slot, 0, normalized_.Frame12(slot.index, source_generation, reversed, fields.camera), 0,
                scene, motion, fields.before_ui ? hudless_.Hudless12(slot.index) : 0, Other(slot, facts),
                fields.motion_layout, fields.alternate_motion_layout);
  }

  bool Publish12(const CaptureSlot& slot, uint64_t source_generation, bool reversed, DXGI_FORMAT format,
                 uint32_t width, uint32_t height, uint64_t key, const SceneProjection& camera = {},
                 std::array<float, 2> raster = {}, SceneSupplement facts = {},
                 uint64_t motion_layout = 0, uint64_t other_motion_layout = 0) {
    if (!facts.reference) facts.reference = current_.sequence - 1;
    const auto plane = MotionFormatIndex(format);
    const auto candidate = plane < motion_planes_.size()
        ? motion_planes_[plane].Candidate12(slot.index, key, facts.reference, width, height) : MotionCandidate{};
    SceneFrame fields;
    if (facts.jitter_known || raster[0] || raster[1]) {
      // Legacy Vulkan D is already normalized to the entire color slot.
      // A separately decoded motion plane can have another active region.
      fields.width = route_.width;
      fields.height = route_.height;
      fields.jitter_u = raster[0];
      fields.jitter_v = raster[1];
      // The WSI fills a nonzero raster only for an actual shifted draw.
      // Its explicitly observed still view carries a valid zero instead.
      fields.jitter_known = !facts.jitter_declared && (raster[0] || raster[1]) ? 2 : 1;
    }
    return Post(slot, 0, normalized_.Frame12(slot.index, source_generation, reversed, camera), 0, fields, candidate,
                0, Other(slot, facts), motion_layout, other_motion_layout);
  }

  bool Publish12(const CaptureSlot& slot) { return Post(slot, 0); }

  bool Publish12(const CaptureSlot& slot, uint64_t source_generation, bool reversed,
                 const SceneProjection& camera = {}) {
    if (route_.api != Api::OPENGL && route_.api != Api::VULKAN) return Post(slot, 0);
    return Post(slot, 0, normalized_.Frame12(slot.index, source_generation, reversed, camera));
  }

  template <class WriteScene = std::nullptr_t>
  bool Submit12(ID3D12CommandQueue* queue, ID3D12Resource* color,
                D3D12_RESOURCE_STATES original_state = D3D12_RESOURCE_STATE_PRESENT, int64_t source_qpc = 0,
                WriteScene write_scene = nullptr) {
    if (!queue || !color || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return false;
    const auto desc = color->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.MipLevels != 1 || desc.DepthOrArraySize != 1
        || desc.Width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || desc.SampleDesc.Count != 1) return false;
    ComPtr<ID3D12Device> device;
    HRESULT hr = S_OK;
    if (FAILED(hr = queue->GetDevice(IID_PPV_ARGS(&device)))) return Failed(hr);
    CaptureSlot target;
    if (!Acquire12(device.Get(), static_cast<uint32_t>(desc.Width), desc.Height, desc.Format, &target)) return false;
    auto& slot = channel_->copies[target.index];
    if (!slot.allocator) {
      slot.texture = target.texture;
      slot.ready = target.ready;
      if (FAILED(hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                                    IID_PPV_ARGS(&slot.list)))) return Failed(hr);
    } else if (FAILED(hr = slot.allocator->Reset()) || FAILED(hr = slot.list->Reset(slot.allocator.Get(), nullptr))) {
      return Failed(hr);
    }
    D3D12_RESOURCE_BARRIER barriers[] = {
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {color, 0, original_state, D3D12_RESOURCE_STATE_COPY_SOURCE}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {target.texture, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST}},
    };
    const auto first = (original_state == D3D12_RESOURCE_STATE_COPY_SOURCE ? 1u : 0u);
    slot.list->ResourceBarrier(2 - first, barriers + first);
    slot.list->CopyResource(target.texture, color);
    for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    slot.list->ResourceBarrier(2 - first, barriers + first);
    DepthFrame depth;
    MotionCandidate motion;
    SceneFrame scene;
    SceneSample other;
    SceneLayout layout;
    uint64_t before_ui = 0;
    if constexpr (!std::is_same_v<WriteScene, std::nullptr_t>) {
      if constexpr (requires {
        write_scene(*channel_, normalized_, motion_planes_, device.Get(), slot.list.Get(),
                    target.index, RequestedDepth(), motion, scene, hudless_, before_ui, other_depth_, other_motion_, other, &layout);
      }) {
        depth = write_scene(*channel_, normalized_, motion_planes_, device.Get(), slot.list.Get(),
                            target.index, RequestedDepth(), motion, scene, hudless_, before_ui, other_depth_, other_motion_, other, &layout);
      } else {
        depth = write_scene(*channel_, normalized_, motion_planes_, device.Get(), slot.list.Get(),
                            target.index, RequestedDepth(), motion);
      }
    }
    if (FAILED(hr = slot.list->Close())) return Failed(hr);
    ID3D12CommandList* lists[] = {slot.list.Get()};
    slot.value = target.value;
    queue->ExecuteCommandLists(1, lists);
    if (FAILED(hr = queue->Signal(target.ready, target.value))) {
      slot.recovery = queue;
      return Failed(hr);
    }
    const auto sequence = source_qpc && source_qpc == current_.source_qpc ? current_.sequence : 0;
    return Post(target, source_qpc, depth, sequence, scene, motion, before_ui, other,
                layout.motion_layout, layout.other_motion_layout);
  }
};

}  // namespace renodx::addons::dlss5::bridge
