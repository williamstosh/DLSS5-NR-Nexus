/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <DirectXPackedVector.h>
#include <d3dcompiler.h>
#include <d3d12sdklayers.h>

#include <algorithm>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#define NR_NEXUS_CARRIER_HOST 1
#include <native_guide_read.hpp>
#include <temporal_client.hpp>
#include <temporal/nvof_stage.hpp>
#include <bridge/scene_reprojection.hpp>

#include "d3d12_test_gpu.hpp"

namespace {
namespace backend = renodx::addons::dlss5::temporal_backend;
using backend::client::GuideSubmission;
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;

struct SignalFaultQueue final : ID3D12CommandQueue {
  ID3D12CommandQueue* real = nullptr;
  bool fail_signal = true;
  uint32_t executions = 0, waits = 0, signals = 0;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override { return real->QueryInterface(iid, out); }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** out) override { return real->GetDevice(iid, out); }
  void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
      const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT, const D3D12_TILE_RANGE_FLAGS*, const UINT*,
      const UINT*, D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
      ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE ExecuteCommandLists(UINT count, ID3D12CommandList* const* lists) override {
    ++executions;
    real->ExecuteCommandLists(count, lists);
  }
  void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE EndEvent() override {}
  HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
    ++signals;
    return (fail_signal ? E_FAIL : real->Signal(fence, value));
  }
  HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* fence, UINT64 value) override {
    ++waits;
    return real->Wait(fence, value);
  }
  HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64*, UINT64*) override { return E_NOTIMPL; }
  D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return real->GetDesc(); }
};

struct Probe {
  std::array<ComPtr<ID3D12Resource>, 3> outputs;
  backend::SubmittedDx12 first_commit, last_commit;
  unsigned commits = 0, discards = 0;
  unsigned shared_records = 0;
};

Probe* probe = nullptr;
unsigned context_destroys = 0;

void Wait(const GuideSubmission::ReadPoint& point) {
  auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Check(event != nullptr, "fence event");
  const auto registration = point.fence->SetEventOnCompletion(point.value, event);
  const auto waited = (SUCCEEDED(registration) ? WaitForSingleObject(event, 5000) : WAIT_FAILED);
  CloseHandle(event);
  Check(waited == WAIT_OBJECT_0 && point.fence->GetCompletedValue() != UINT64_MAX, "healthy queue retirement");
}

void CheckDeferredNvof(d3d12_test::Gpu& gpu) {
  using backend::MotionSourceDx12;
  using backend::Result;
  SignalFaultQueue queue;
  queue.real = gpu.queue.Get();
  queue.fail_signal = false;
  struct Fixture {
    backend::dx12::NvofMotionStage flow;
    ComPtr<ID3D12Fence> vectors;
    ComPtr<ID3D12Resource> motion;
    unsigned stages = 0, records = 0, commits = 0, discards = 0;
    bool fallback = false;
  } fixture;
  fixture.flow.upload_queue = &queue;
  fixture.motion = gpu.Texture(32, 32, DXGI_FORMAT_R16G16_FLOAT);
  auto color = gpu.Texture(32, 32, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto other = gpu.Texture(32, 32, DXGI_FORMAT_R8G8B8A8_UNORM);
  ComPtr<ID3D12Fence> writer;
  Check(SUCCEEDED(gpu.device->CreateFence(1, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&writer)))
        && SUCCEEDED(gpu.device->CreateFence(1, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fixture.vectors))),
        "independent snapshot and vector fences");
  GuideSubmission submission;
  backend::client::Delivery delivery;
  auto context = std::make_shared<backend::client::Dx12Context>(
      gpu.device.Get(), 32, 32, DXGI_FORMAT_R8G8B8A8_UNORM, backend::Shader{});
  context->module = std::make_shared<backend::client::Module>();
  context->native = &fixture;
  delivery.context = context;
  auto& module = *context->module;
  module.destroy = +[](void*) noexcept {};
  module.commit = +[](void* raw, const backend::SubmittedDx12*) noexcept { ++static_cast<Fixture*>(raw)->commits; };
  module.discard_nvof = +[](void* raw, const backend::FrameDx12* frame) noexcept {
    auto& state = *static_cast<Fixture*>(raw);
    ++state.discards;
    state.flow.Discard(*frame);
  };
  module.release_completed_nvof_sources = +[](void* raw) noexcept {
    static_cast<Fixture*>(raw)->flow.ReleaseCompletedSources();
  };
  module.record_shared_guides = +[](void* raw, const backend::FrameDx12* frame, backend::AmdFlowRefinement,
      backend::OutputDx12* output, MotionSourceDx12* origin, backend::AmdFlowReceiptDx12*,
      backend::StandaloneDepthPrefixDx12*, backend::DepthPolicy) noexcept {
    auto& state = *static_cast<Fixture*>(raw);
    ++state.records;
    auto& product = state.flow.products[frame->slot];
    const bool staged = product.Matches(*frame) && !state.fallback;
    if (staged && !state.flow.OrderVectors(product)) return Result::FAILED;
    *origin = staged ? MotionSourceDx12::NV_ESTIMATED : MotionSourceDx12::AMD_ESTIMATED;
    *output = {.result = Result::READY, .motion = state.motion.Get(), .source_generation = frame->source_generation,
               .source_sequence = frame->source_sequence, .motion_ready = true};
    return Result::READY;
  };
  backend::FrameDx12 frame{.color = color.Get(), .source_generation = 3, .source_sequence = 1};
  constexpr auto policy = backend::DepthPolicy::FIXED_PLANE;
  const auto serial = [&] {
    return submission.Submit(&queue, frame, {}, &delivery, nullptr, 0, nullptr, {}, nullptr, nullptr,
                             {}, nullptr, nullptr, false, false, policy);
  };
  const backend::NvofOptionDx12 options{.shader = {.data = &fixture, .size = 1}};
  const auto stage = [&] {
    return submission.TryStage(&queue, frame, {}, &delivery, writer.Get(), 1, options, {}, policy);
  };
  Check(!stage() && serial(), "a new producer starts on the ordinary path");
  Wait({delivery.fence, delivery.value});
  Check(submission.RetireVideoSourceForResize() && queue.signals == 1, "ordinary guides add no resize marker");
  ++frame.source_sequence;
  Check(!stage(), "an older companion keeps immediate staging");
  module.stage_nvof_deferred = +[](void* raw, const backend::StageNvofDx12* request, const backend::NvofTuningDx12*,
      const backend::AnalysisExtent*, backend::NvofOutcomeDx12* result, backend::NvofSettingsReceiptDx12* settings,
      backend::DeviceIdentityDx12) noexcept {
    auto& state = *static_cast<Fixture*>(raw);
    ++state.stages;
    const auto& source = *request->source;
    if (FAILED(request->queue->Wait(request->source_fence, request->source_value))) return result->result = Result::FAILED;
    state.flow.products[source.slot] = {.receipt = {.fence = state.vectors.Get(), .value = 1}, .result = Result::READY,
        .generation = source.source_generation, .sequence = source.source_sequence,
        .application_color = source.color, .copied = true, .pending_wait = true};
    settings->initialized_grid = 4;
    return result->result = Result::READY;
  };
  module.record_scene_compose = +[](void*, const backend::FrameDx12*, const backend::SceneMotionDx12*, uint64_t,
                                     backend::SceneCompositionDx12*, const backend::SparseMotionDx12*,
                                     backend::CompositionSourceDx12) noexcept { return false; };
  module.submit_scene_compose = +[](void*, ID3D12CommandQueue*) noexcept {};
  Check(!stage() && !fixture.stages, "the picture route gets the application frame before deferred optical flow");
  module.record_scene_compose = nullptr;
  module.submit_scene_compose = nullptr;
  frame.native_depth = other.Get();
  Check(!stage(), "native depth cannot be delayed past its original borrow");
  frame.native_depth = nullptr;
  Check(stage() && stage() && !serial() && fixture.stages == 1 && fixture.records == 1 && queue.waits == 1
        && !delivery.HasGuides(3, 2), "snapshot is ordered once without a vector wait or premature publication");
  Check(submission.Staged(gpu.queue.Get(), color.Get(), 3, 2, writer.Get(), 1)
        && !submission.Staged(&queue, other.Get(), 3, 2, writer.Get(), 1)
        && !submission.Staged(&queue, color.Get(), 4, 2, writer.Get(), 1)
        && !submission.Staged(&queue, color.Get(), 3, 3, writer.Get(), 1)
        && !submission.Staged(&queue, color.Get(), 3, 2, fixture.vectors.Get(), 1)
        && !submission.Staged(&queue, color.Get(), 3, 2, writer.Get(), 2), "match the exact queue, source and writer");
  auto moved = std::move(submission);
  Check(!submission.SubmitStaged(&delivery) && moved.SubmitStaged(&delivery) && !moved.SubmitStaged(&delivery)
        && queue.waits == 2 && fixture.stages == 1 && fixture.commits == 2 && fixture.discards == 0
        && delivery.HasGuides(3, 2) && delivery.motion_source == MotionSourceDx12::NV_ESTIMATED
        && delivery.nvof_settings.initialized_grid == 4, "one vector wait and one delivery survive ownership transfer");
  Check(moved.RetireVideoSourceForResize() && queue.signals == 2 && delivery.fence->GetCompletedValue() >= delivery.value,
        "a submitted delayed source reuses its existing guide tail");
  submission = std::move(moved);
  ++frame.source_sequence;
  Check(stage(), "stage a frame before a resize");
  ComPtr<ID3D12Fence> gate;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))
        && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fixture.flow.upload_fence))),
        "independent upload gate");
  auto& upload = fixture.flow.conversions[0];
  upload.source = color;
  upload.value = 1;
  const auto blocked = gpu.queue->Wait(gate.Get(), 1);
  const auto uploaded = gpu.queue->Signal(fixture.flow.upload_fence.Get(), 1);
  submission.CancelStaged();
  submission.ReleaseCompletedSourceColors(delivery);
  const bool retained = upload.source && fixture.flow.upload_fence->GetCompletedValue() == 0;
  queue.fail_signal = true;
  const bool rejected = !submission.RetireVideoSourceForResize();
  queue.fail_signal = false;
  Check(SUCCEEDED(gate->Signal(1)) && SUCCEEDED(blocked) && SUCCEEDED(uploaded) && retained && rejected,
        "polling and a failed tail signal preserve the outstanding upload read");
  Check(submission.RetireVideoSourceForResize() && fixture.flow.upload_fence->GetCompletedValue() == 1
        && queue.signals == 4 && submission.submitted == delivery.value, "resize drains only the cancelled snapshot");
  submission.ReleaseCompletedSourceColors(delivery);
  Check(!upload.source && !submission.SubmitStaged(&delivery) && fixture.discards == 1
        && submission.RetireVideoSourceForResize() && queue.signals == 4, "one cancellation and no repeated resize wait");
  Check(stage(), "stage the next frame before a failed tail signal");
  queue.fail_signal = true;
  const bool published = submission.SubmitStaged(&delivery);
  queue.fail_signal = false;
  Check(!published && !delivery.HasGuides(3, 3) && fixture.discards == 1 && fixture.commits == 2,
        "an executed vector read cannot be cancelled on Signal failure");
  Check(submission.RetireVideoSourceForResize() && fixture.commits == 3 && fixture.discards == 1,
        "the recovered tail commits the exact vector read");
  ++frame.source_sequence;
  delivery.context = context;
  Check(serial(), "prime the next source after the failed delivery");
  Wait({delivery.fence, delivery.value});
  ++frame.source_sequence;
  const auto executions = queue.executions;
  fixture.fallback = true;
  Check(stage() && !submission.SubmitStaged(&delivery) && queue.executions == executions && fixture.discards == 2,
        "a missing staged product must not execute a fallback read of post-effects colour");
  auto& slot = *submission.slots[submission.next_guide_slot];
  Check(slot.commands != nullptr, "a rejected model result keeps a healthy closed list");
  auto* allocator = slot.allocator.Get();
  slot.commands.Reset();
  delivery.context = context;
  ++frame.source_sequence;
  Check(serial() && slot.commands && slot.allocator.Get() == allocator, "recreate only the discarded guide list");
  Wait({delivery.fence, delivery.value});
  Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&upload.allocator)))
        && upload.Open(gpu.device.Get()) && upload.Close(), "open and close a fresh conversion list");
  allocator = upload.allocator.Get();
  upload.commands.Reset();
  Check(upload.Open(gpu.device.Get()) && upload.Close() && upload.allocator.Get() == allocator,
        "recreate only the discarded conversion list");
  std::cout << "PASS WARP+MOCK deferred NVOF snapshot identity, ordering, cancellation and recovery\n";
}

void CheckEarlySceneDepth(d3d12_test::Gpu& gpu) {
  using backend::MotionSourceDx12;
  using backend::client::DepthBindingDx12;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  auto color = gpu.Texture();
  auto captured = gpu.Texture(8, 8, DXGI_FORMAT_R32_FLOAT, read);
  struct Fixture {
    ComPtr<ID3D12Resource> motion, depth;
    MotionSourceDx12 origin = MotionSourceDx12::AMD_ESTIMATED;
    bool stale = false;
  } fixture{gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT), gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT)};
  // Mock only the companion output. The production early copy, queue
  // signal, slot lease and both texture readbacks run on WARP.
  gpu.Write(fixture.motion.Get(), 0x2a);
  gpu.Write(fixture.depth.Get(), 0x39);
  gpu.Transition(fixture.motion.Get(), D3D12_RESOURCE_STATE_COMMON, read);
  gpu.Transition(fixture.depth.Get(), D3D12_RESOURCE_STATE_COMMON, read);
  gpu.Submit();
  GuideSubmission submission;
  backend::client::Delivery delivery;
  delivery.context = std::make_shared<backend::client::Dx12Context>(
      gpu.device.Get(), 8, 8, color->GetDesc().Format, backend::Shader{});
  delivery.context->module = std::make_shared<backend::client::Module>();
  delivery.context->native = &fixture;
  auto& module = *delivery.context->module;
  module.destroy = +[](void*) noexcept {};
  module.commit = +[](void*, const backend::SubmittedDx12*) noexcept {};
  module.record_shared_guides = +[](void* raw, const backend::FrameDx12* frame, backend::AmdFlowRefinement,
      backend::OutputDx12* output, MotionSourceDx12* origin, backend::AmdFlowReceiptDx12*,
      backend::StandaloneDepthPrefixDx12*, backend::DepthPolicy) noexcept {
    const auto& state = *static_cast<Fixture*>(raw);
    *origin = state.origin;
    *output = {.result = backend::Result::READY, .motion = state.motion.Get(), .depth = state.depth.Get(),
        .source_generation = frame->source_generation, .source_sequence = frame->source_sequence - state.stale,
        .width = 8, .height = 8, .motion_ready = true, .depth_ready = true};
    return output->result;
  };
  backend::FrameDx12 frame{.color = color.Get(), .source_generation = 4, .native_depth = captured.Get()};
  const auto submit = [&](bool requested, ID3D12Resource* confirmed) {
    ++frame.source_sequence;
    auto lease = confirmed ? std::make_shared<ComPtr<ID3D12Resource>>(confirmed) : nullptr;
    std::weak_ptr<ComPtr<ID3D12Resource>> storage = lease;
    Check(submission.Submit(gpu.queue.Get(), frame, {}, &delivery, nullptr, 0, nullptr, {}, nullptr, nullptr,
              {}, nullptr, nullptr, false, false, backend::DepthPolicy::FIXED_PLANE, requested, false, false,
              nullptr, nullptr, false, std::shared_ptr<ID3D12Resource>(lease, confirmed)),
          "guide delivery remains available independently of an early copy");
    lease.reset();
    Check(storage.expired() == (!confirmed || confirmed != frame.native_depth),
          "only a matching depth input retains its snapshot lease on submit");
    Wait({delivery.fence, delivery.value});
    submission.ReleaseCompletedSceneDepth();
    Check(storage.expired(), "a finished scene read can recycle before the guide ring wraps");
    return delivery.xefg_snapshot;
  };
  const auto early = submit(true, captured.Get());
  Check(early && early->source_epoch == frame.source_generation && early->source_sequence == frame.source_sequence
            && early->fence == delivery.fence && early->value == delivery.value
            && early->originals[0].Get() == delivery.guides.motion && early->originals[1].Get() == delivery.guides.depth
            && early->images[0] != early->originals[0] && early->images[1] != early->originals[1]
            && delivery.depth_binding == DepthBindingDx12::NATIVE && !delivery.HasNativeMotion(),
        "estimated flow and normalized scene depth share one early guide receipt");
  Check(!submit(false, captured.Get()) && !submit(true, nullptr) && !submit(true, color.Get()),
        "no early copy for an unrequested, unconfirmed or mismatched supplied depth");
  frame.reset = true;
  Check(!submit(true, captured.Get()), "a discontinuity cannot reuse a scene depth claim");
  frame.reset = false;
  fixture.stale = true;
  Check(!submit(true, captured.Get()), "a different companion sequence cannot publish an early pair");
  fixture.stale = false;
  fixture.origin = MotionSourceDx12::NATIVE;
  Check(!submit(true, captured.Get()), "native motion retains its own handoff");
  fixture.origin = MotionSourceDx12::NV_ESTIMATED;
  Check(submit(true, captured.Get()) != nullptr, "NVOF has the same scene depth contract as AMD flow");
  for (auto* source : {fixture.motion.Get(), fixture.depth.Get()}) {
    gpu.Transition(source, read, D3D12_RESOURCE_STATE_COMMON);
    gpu.Write(source, 0x11);
    gpu.Transition(source, D3D12_RESOURCE_STATE_COMMON, read);
  }
  gpu.Submit();
  for (auto slot = submission.next_guide_slot; slot != 0 && slot < backend::RING_SIZE; ++slot) submit(false, nullptr);
  Check(submission.next_guide_slot == 0 && !submit(true, captured.Get()),
        "the reader still owns the first early images at ring wrap");
  frame.native_motion = fixture.motion.Get();
  Check(!submit(true, captured.Get()), "supplied motion cannot enter through an estimated fallback");
  frame.native_motion = nullptr;
  frame.native_depth = fixture.depth.Get();
  Check(!submit(true, fixture.depth.Get()), "raw depth must not stand in for the normalized companion output");
  frame.native_depth = nullptr;
  Check(submit(true, nullptr) && delivery.depth_binding == DepthBindingDx12::FIXED_PLANE,
        "the existing plane-only handoff remains available");
  for (size_t i = 0; i < early->images.size(); ++i) {
    auto* image = early->images[i].Get();
    const auto transfer = gpu.CreateTextureTransfer(image);
    gpu.Transition(image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(image, transfer);
    gpu.Transition(image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    const auto pixels = gpu.ReadTexture(transfer);
    Check(!pixels.empty() && std::ranges::all_of(pixels, [i](uint8_t byte) { return byte == (i ? 0x39 : 0x2a); }),
          "the early lease retains both original output patterns");
  }
  std::cout << "PASS WARP+MOCK early XeFG scene depth, source identity and retained guide lease\n";
}

void CheckCarrierNormalization(d3d12_test::Gpu& gpu, const backend::CreateDx12& info, ID3D12Resource* color,
                               ID3D12Resource* motion, ID3D12Resource* game_depth, const auto& read_field, const char* evidence) {
  namespace bridge = renodx::addons::dlss5::bridge;
  GuideSubmission producer;
  backend::client::Delivery delivered;
  GuideSubmission::ReadPoint read;
  backend::FrameDx12 frame{.color = color, .source_generation = 19, .motion_to_uv_x = .5f};
  bridge::SceneProjection previous{}, current{};
  for (unsigned i = 0; i < 16; i += 5) previous.world_to_clip[i] = current.world_to_clip[i] = 1.0;
  previous.world_to_clip[2] = .5;
  previous.world_to_clip[6] = -.25;
  bridge::CameraHistory history;
  backend::SceneMotionDx12 camera;
  Check(!history.Advance(previous, false, 7, 0, camera.camera)
            && !history.Advance(previous, false, 10, 8, camera.camera)
            && history.Advance(current, false, 15, 10, camera.camera),
        "use the actual preceding base, not the preceding mailbox or a stale view");
  backend::SceneMotionDx12 reversed;
  Check(!history.Advance({}, true, 16, 15, reversed.camera)
            && !history.Advance(previous, true, 17, 16, reversed.camera)
            && history.Advance(current, true, 18, 17, reversed.camera)
            && reversed.camera[2] == .5f && reversed.camera[6] == -.25f,
        "missing camera interrupts only reconstruction, reverse depth is not mirrored");
  const auto send = [&](const GuideSubmission::NativeStates& inputs, const backend::SceneMotionDx12* scene = nullptr) {
    return producer.Submit(gpu.queue.Get(), frame, info.guides_shader, &delivered,
        nullptr, 0, nullptr, {}, nullptr, nullptr, {}, nullptr, &read, false, false,
        backend::DepthPolicy::FIXED_PLANE, false, false, true, &inputs, nullptr, false, {}, false, scene);
  };
  ComPtr<ID3D12DebugCommandQueue> debug;
  gpu.queue.As(&debug);
  ComPtr<ID3D12Resource> imported_depth;
  bridge::DepthHistory imported_history;
  enum class Turn { DEPTH, DENSE, PRIME, EARLY, LATE };
  const auto check_depth = [&](DXGI_FORMAT format, auto value, uint8_t half_high, Turn turn) {
    const bool supplement = turn == Turn::DENSE;
    const bool early = turn == Turn::EARLY;
    const bool late = turn == Turn::LATE;
    frame.native_motion = nullptr;
    auto image = gpu.Texture(info.width, info.height, format, D3D12_RESOURCE_STATE_COPY_DEST);
    auto transfer = gpu.CreateTextureTransfer(image.Get());
    const std::vector<decltype(value)> pixels(info.width * info.height, value);
    const auto* data = reinterpret_cast<const uint8_t*>(pixels.data());
    gpu.UploadTexture(image.Get(), transfer, data, pixels.size() * sizeof(value), info.width * sizeof(value));
    gpu.Transition(image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();

    ++frame.source_sequence;
    frame.native_depth = nullptr;
    frame.native_depth_inverted = false;
    const bridge::SourceIdentity source{.generation = frame.source_generation, .sequence = frame.source_sequence,
                                        .display_epoch = 3, .publisher_thread = GetCurrentThreadId()};
    // Only the chain identity is a stand-in. The imported image, consumer
    // list, companion and queue completion all use the selected device.
    bridge::DepthDelivery view{.key = {source.generation, source.sequence, source.display_epoch},
        .application = gpu.allocator.Get(), .application_color = color, .queue = gpu.queue.Get(),
        .device = gpu.device.Get(), .image = image.Get(),
        .history = {.resource_generation = (early || late || turn == Turn::PRIME) ? 61u : 40 + source.sequence,
                    .format = format,
                    .reversed = supplement ? 1u : 0u, .before_clear = supplement ? 0u : 1u},
        .width = info.width, .height = info.height};
    GuideSubmission::NativeStates inputs;
    Check(view.Request(source, view.application, color, gpu.queue.Get(), gpu.device.Get(),
                       info.width, info.height, renodx::utils::directx::SameNativeObject)
              && inputs.BindCarrier(&view, frame) && !view.reading && !view.value
              && frame.native_depth == image.Get() && frame.native_depth_inverted
              && inputs.depth == D3D12_RESOURCE_STATE_COMMON,
          "binding a current near-one Carrier depth does not begin a GPU read");
    const bool submitted = send(inputs, early ? &camera : nullptr);
    ComPtr<ID3D12Fence> returned;
    returned.Attach(view.completion);  // Resolve transfers one reference to the import.
    Check(submitted && read && !view.reading && returned == read.fence && view.value == read.value
              && delivered.fence == returned && delivered.value == view.value
              && delivered.HasGuides(source.generation, source.sequence) && delivered.SuppliedDepth()
              && delivered.SuppliedMotion() == early && delivered.discovered_depth && delivered.carrier_depth == view.history
              && delivered.depth_binding == backend::client::DepthBindingDx12::NATIVE
              && delivered.guides.depth != image.Get() && delivered.guides.depth->GetDesc().Format == DXGI_FORMAT_R16_FLOAT,
          "the Carrier receives the exact normalized depth submission and its original history");
    Wait({.fence = returned, .value = view.value});
    Check(!debug || debug->AssertResourceState(image.Get(), 0, D3D12_RESOURCE_STATE_COMMON),
          "the imported Carrier image returns to COMMON");
    gpu.Transition(image.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(image.Get(), transfer);
    gpu.Transition(image.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    const auto original = gpu.ReadTexture(transfer);
    Check(original.size() == pixels.size() * sizeof(value) && std::equal(original.begin(), original.end(), data),
          "the Carrier depth image remains unchanged for its next owner");

    if (supplement) {
      imported_depth = image;
      imported_history = view.history;
      auto* normalized = delivered.guides.depth;
      frame.native_motion = motion;
      Check(send(inputs) && read && read.value > view.value && read.fence == returned
                && delivered.HasSuppliedGuides(source.generation, source.sequence)
                && !delivered.HasNativePair(source.generation, source.sequence) && delivered.HasGameMotion()
                && producer.slots[producer.tail_slot]->inputs[2] == nullptr && !view.reading
                && view.completion == returned.Get() && delivered.guides.depth == normalized
                && delivered.discovered_depth && delivered.carrier_depth == view.history,
            "late motion keeps the first depth, its history and its earlier Carrier completion");
      Wait(read);
      const auto m = read_field(delivered.guides.motion);
      Check(m[0] == 0 && m[1] == 0x34 && m[2] == 0 && m[3] == 0xb8,
            "the real companion normalizes the independent motion field");
    }
    if (early || late) {
      const auto* normalized = delivered.guides.depth;
      const auto* source_color = delivered.guides.source_color;
      if (late) {
        // The imported image has already been resolved. No second reservation,
        // transition or lifetime extension on the rotating IPC slot is legal.
        frame.native_depth = nullptr;
        frame.visible_x = 1;
        Check(!send({}, &camera) && !read && delivered.value == view.value,
              "another source rectangle cannot borrow a retained guide");
        frame.visible_x = 0;
        frame.depth_view_scale_x = .5f;
        Check(send({}, &camera) && read && read.fence == returned && read.value > view.value
                  && !producer.slots[producer.tail_slot]->inputs[2] && !view.reading
                  && view.completion == returned.Get() && delivered.guides.depth == normalized
                  && delivered.guides.source_color == source_color,
              "late scene camera borrows only the same frame's private guide");
        Wait(read);
        frame.depth_view_scale_x = 1.f;
      }
      Check(delivered.HasSuppliedGuides(source.generation, source.sequence)
                && delivered.reconstructed_motion && !delivered.HasNativeMotion() && !delivered.HasGameMotion()
                && delivered.discovered_depth && delivered.carrier_depth == view.history && !delivered.raster_jitter_uv,
            "a camera-derived field never claims native game motion or an unknown phase");
      const auto motion_bytes = read_field(delivered.guides.motion);
      uint16_t bits[2]{};
      std::memcpy(bits, motion_bytes.data(), sizeof(bits));
      const float z = 1.f - static_cast<float>(value);
      Check(DirectX::PackedVector::XMConvertHalfToFloat(bits[0]) == z * .25f
                && DirectX::PackedVector::XMConvertHalfToFloat(bits[1]) == z * .125f,
            "early and late cameras use this frame's actual Z, with one depth-domain conversion");
    }
    const auto actual = read_field(delivered.guides.depth);
    Check(actual.size() == pixels.size() * 2, "full normalized Carrier depth extent");
    for (size_t i = 0; i < actual.size(); i += 2) {
      Check(actual[i] == 0 && actual[i + 1] == half_high, "preserve near-one Carrier Z without double inversion");
    }
  };
  check_depth(DXGI_FORMAT_R16_FLOAT, uint16_t{0x3600}, 0x36, Turn::DEPTH);  // 0.375
  check_depth(DXGI_FORMAT_R32_FLOAT, .625f, 0x39, Turn::DENSE);
  check_depth(DXGI_FORMAT_R32_FLOAT, .5f, 0x38, Turn::PRIME);
  check_depth(DXGI_FORMAT_R32_FLOAT, .75f, 0x3a, Turn::EARLY);
  check_depth(DXGI_FORMAT_R32_FLOAT, .25f, 0x34, Turn::LATE);
  const auto last = delivered.value;
  ++frame.source_sequence;
  Check(!send({}, &camera) && !read && delivered.value == last,
        "a camera cannot borrow a previous-frame depth even with the same resource generation");
  frame.native_motion = motion;
  frame.native_depth = game_depth;
  Check(send({}) && read && delivered.SuppliedDepth() && !delivered.discovered_depth
            && delivered.carrier_depth == bridge::DepthHistory{},
        "a subsequent game depth replaces the Carrier history");
  Wait(read);

  // The active half contains unjittered UV displacement. Linear sampling
  // at the rightmost output column must not bleed in the unused half.
  auto imported = gpu.Texture(info.width, info.height, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
  auto upload = gpu.CreateTextureTransfer(imported.Get());
  using Vector = std::array<uint16_t, 2>;
  constexpr Vector UV{0x3000, 0xb400};  // 0.125, -0.25
  std::vector<Vector> vectors(info.width * info.height, Vector{0x3800, 0x3800});
  for (uint32_t y = 0; y < info.height; ++y) {
    std::fill_n(vectors.begin() + y * info.width, info.width / 2, UV);
  }
  gpu.UploadTexture(imported.Get(), upload, reinterpret_cast<const uint8_t*>(vectors.data()),
                    vectors.size() * sizeof(Vector), info.width * sizeof(Vector));
  gpu.Transition(imported.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  gpu.Submit();

  {
    bridge::SceneDelivery scene{};
    scene.depth = {.image = imported_depth.Get(), .history = imported_history, .width = info.width, .height = info.height};
    scene.fields = {.width = info.width, .height = info.height / 2, .has_depth = 1};
    scene.Decoded(imported.Get(), {.width = info.width / 2, .height = info.height});
    scene.have_motion = scene.have_depth = true;
    GuideSubmission::NativeStates inputs;
    backend::FrameDx12 bound{};
    Check(inputs.BindCarrier(&scene.depth, bound, &scene)
              && bound.motion_view_scale_x == .5f && bound.motion_view_scale_y == 1.f
              && bound.depth_view_scale_x == 1.f && bound.depth_view_scale_y == .5f,
          "independent M and D rectangles reach the guide recorder");
    scene.have_motion = scene.have_depth = false;
    scene.fields.jitter_known = 2;
    scene.fields.jitter_u = .25f / info.width;
    bound = {};
    GuideSubmission::NativeStates phase;
    Check(!phase.BindCarrier(&scene.depth, bound, &scene) && !phase.carrier && bound.native_jitter_known
              && bound.native_jitter_u == scene.fields.jitter_u && !scene.depth.reading && !scene.depth.value,
          "source phase alone does not claim an imported image or a release point");
  }
  enum class Mix { MOTION_ONLY, GAME_MOTION, GAME_DEPTH, PHASE_ONLY_ON_GAME_DEPTH };
  for (const auto mix : {Mix::MOTION_ONLY, Mix::GAME_MOTION, Mix::GAME_DEPTH, Mix::PHASE_ONLY_ON_GAME_DEPTH}) {
    const bool game_m = mix == Mix::GAME_MOTION;
    const bool depth_phase = mix == Mix::PHASE_ONLY_ON_GAME_DEPTH;
    const bool game_d = mix == Mix::GAME_DEPTH || depth_phase;
    const bool pair = game_m || game_d;
    const bridge::SourceIdentity source{.generation = frame.source_generation, .sequence = frame.source_sequence + 1,
                                        .display_epoch = 3, .publisher_thread = GetCurrentThreadId()};
    frame = {.color = color, .source_generation = source.generation, .source_sequence = source.sequence,
             .native_motion = game_m ? motion : nullptr, .native_depth = game_d ? game_depth : nullptr,
             .motion_to_uv_x = .5f, .native_depth_inverted = false, .motion_includes_jitter = true,
             .native_jitter_known = true, .native_jitter_u = .25f, .native_jitter_v = depth_phase ? -.125f : 0.f};
    bridge::SceneDelivery scene{};
    auto& view = scene.depth;
    view = {.key = {source.generation, source.sequence, source.display_epoch},
            .application = gpu.allocator.Get(), .application_color = color, .queue = gpu.queue.Get(),
            .device = gpu.device.Get(), .image = pair ? imported_depth.Get() : nullptr,
            .history = pair ? imported_history : bridge::DepthHistory{}, .width = info.width, .height = info.height};
    scene.motion = imported.Get();
    scene.fields = {.reference = source.sequence - 1, .width = info.width / 2, .height = info.height, .jitter_u = .125f,
                    .kind = pair ? bridge::MotionKind::DISCOVERED : bridge::MotionKind::RECONSTRUCTED,
                    .jitter_known = static_cast<uint8_t>(!depth_phase), .has_depth = static_cast<uint8_t>(pair)};
    scene.have_motion = true;
    scene.have_depth = pair;
    GuideSubmission::NativeStates inputs;
    Check(view.Request(source, view.application, color, gpu.queue.Get(), gpu.device.Get(),
                       info.width, info.height, renodx::utils::directx::SameNativeObject)
              && inputs.BindCarrier(&view, frame, &scene) && !view.reading && !view.value
              && frame.native_motion == (game_m ? motion : imported.Get())
              && frame.native_depth == (game_d ? game_depth : view.image) && frame.motion_includes_jitter == game_m,
          "bind only missing fields and keep the selected motion convention");
    const auto before = delivered.value;
    const bool submitted = send(inputs);
    ComPtr<ID3D12Fence> returned;
    returned.Attach(view.completion);
    Check(submitted && read && !view.reading && producer.queue == gpu.queue && returned == read.fence
              && returned == delivered.fence && view.value == read.value && delivered.value == read.value && read.value > before
              && delivered.HasGuides(source.generation, source.sequence) && delivered.SuppliedMotion()
              && delivered.context->native_only && !producer.scene_motion_context && !delivered.amd_analysis.width
              && delivered.nvof.result == backend::Result::UNSUPPORTED,
          "Carrier motion uses only the native recorder and releases on its actual queue completion");
    Wait(read);
    Check(delivered.HasGameMotion() == game_m && delivered.discovered_motion == game_d
              && delivered.reconstructed_motion == !pair && delivered.discovered_depth == game_m
              && delivered.carrier_depth == (game_m ? imported_history : bridge::DepthHistory{})
              && delivered.SuppliedDepth() == pair && !delivered.HasNativePair(source.generation, source.sequence),
          "mixed fields retain independent origins");
    Check(delivered.raster_jitter_uv == (depth_phase ? std::array{.25f, -.125f} : std::array{game_m ? .25f : .125f, 0.f}),
          "Carrier uses the motion owner's phase when available and keeps same-frame depth phase otherwise");
    Check(!debug || (debug->AssertResourceState(imported.Get(), 0, D3D12_RESOURCE_STATE_COMMON)
                     && debug->AssertResourceState(imported_depth.Get(), 0, D3D12_RESOURCE_STATE_COMMON)),
          "shared Carrier fields return to COMMON");
    const auto m = read_field(delivered.guides.motion);
    // Game X = 0.5 * 0.5 + (0.25 - 0.125). The imported field needs no second correction.
    const Vector expected = game_m ? Vector{0x3600, 0xb800} : UV;
    Check(m.size() == vectors.size() * sizeof(Vector) && !std::memcmp(m.data(), expected.data(), sizeof(Vector))
              && !std::memcmp(m.data() + (info.width - 1) * sizeof(Vector), expected.data(), sizeof(Vector)),
          "first and last motion columns use the active rectangle and exactly one phase correction");
    if (pair) {
      const auto d = read_field(delivered.guides.depth);
      Check(d.size() == vectors.size() * 2 && d[0] == 0 && d[1] == (game_d ? 0x3a : 0x39),
            "forward game depth becomes 0.75 while imported near-one depth remains 0.625");
    } else {
      Check(!delivered.guides.depth_ready && !delivered.guides.depth
                && delivered.depth_binding == backend::client::DepthBindingDx12::UNAVAILABLE,
            "motion alone never reports the previous depth or a fallback plane");
    }
  }
  // Active UVs occupy the left half of a shared allocation. The same
  // zero pair denotes a real stationary sample or no sample at all.
  auto mask = gpu.Texture(info.width, info.height, DXGI_FORMAT_R8_UINT, D3D12_RESOURCE_STATE_COPY_DEST);
  auto mask_upload = gpu.CreateTextureTransfer(mask.Get());
  std::vector<uint8_t> tags(vectors.size(), 2);
  const uint32_t row = info.height / 2;
  for (uint32_t x = 0; x < info.width / 2; ++x) {
    const auto i = row * info.width + x;
    if (x < 16) tags[i] = 0;
    if (x < 32) vectors[i] = {};
    else if (x < 48) tags[i] = 1;
  }
  gpu.Transition(imported.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.UploadTexture(imported.Get(), upload, reinterpret_cast<const uint8_t*>(vectors.data()),
                    vectors.size() * sizeof(Vector), info.width * sizeof(Vector));
  gpu.UploadTexture(mask.Get(), mask_upload, tags.data(), tags.size(), info.width);
  gpu.Transition(imported.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  gpu.Transition(mask.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  gpu.Submit();
  for (const unsigned turn : {0u, 1u, 2u, 3u, 4u, 5u}) {
    const bool cut = turn >= 2;
    const bool masked = turn <= 2;
    const bool dense_contract = turn == 3 || turn == 4;
    const bool unproven = turn == 5;
    const bool with_depth = turn != 0;
    if (cut && masked) {
      // A source cut contains only actual current object pixels.
      std::replace(tags.begin(), tags.end(), uint8_t{1}, uint8_t{0});
      gpu.Transition(mask.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.UploadTexture(mask.Get(), mask_upload, tags.data(), tags.size(), info.width);
      gpu.Transition(mask.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      gpu.Submit();
    }
    const bridge::SourceIdentity source{.generation = frame.source_generation, .sequence = frame.source_sequence + 1,
                                        .display_epoch = 3, .publisher_thread = GetCurrentThreadId()};
    frame = {.color = color, .source_generation = source.generation, .source_sequence = source.sequence,
             .native_depth = with_depth && !cut ? game_depth : nullptr, .native_depth_inverted = false};
    bridge::SceneDeliverySample sample;
    auto& scene = sample.delivery.scene;
    auto& view = scene.depth;
    view = {.key = {source.generation, source.sequence, source.display_epoch},
            .application = gpu.allocator.Get(), .application_color = color, .queue = gpu.queue.Get(),
            .device = gpu.device.Get(), .image = cut ? imported_depth.Get() : nullptr,
            .history = cut ? imported_history : bridge::DepthHistory{}, .width = info.width, .height = info.height};
    scene.fields = {.reference = source.sequence - 1, .width = info.width / 2, .height = info.height,
                    .kind = bridge::MotionKind::DISCOVERED};
    scene.motion = imported.Get();
    scene.have_motion = true;
    scene.have_depth = cut;
    sample.coverage = masked ? mask.Get() : nullptr;
    sample.facts.reset = cut;
    if (dense_contract) {
      scene.fields.motion = 1;  // Recognized source-wire normalized vector.
      if (turn == 3) {
        scene.fields.jitter_known = 1;
        scene.fields.jitter_u = .125f;
        sample.facts.jitter_declared = true;
        sample.facts.jitter_known = true;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto masked_before = renodx::addons::dlss5::scene_feed::refinements.masked_submissions.load();
#endif
    bridge::DepthScope scope(sample);
    GuideSubmission::NativeStates inputs;
    Check(view.Request(source, view.application, color, gpu.queue.Get(), gpu.device.Get(),
                       info.width, info.height, renodx::utils::directx::SameNativeObject)
              && inputs.BindCarrier(&view, frame, &scene) && frame.reset == cut
               && frame.native_motion == (unproven ? nullptr : imported.Get())
               && inputs.coverage == sample.coverage && inputs.current_motion == dense_contract
               && send(inputs) && read && view.value == read.value,
          "an R8 plane travels with the decoded UV read and does not require D");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(renodx::addons::dlss5::scene_feed::refinements.masked_submissions.load() == masked_before + (masked ? 1 : 0),
          "report the submitted motion and coverage together");
#endif
    ComPtr<ID3D12Fence> returned;
    returned.Attach(view.completion);
    Wait(read);
    Check(returned == read.fence && delivered.SuppliedMotion() != unproven && delivered.SuppliedDepth() == with_depth
              && (!debug || debug->AssertResourceState(mask.Get(), 0, D3D12_RESOURCE_STATE_COMMON)),
          "the borrowed mask returns to COMMON with the same queue signal");
    if (unproven) {
      Check(delivered.reset && delivered.discovered_depth && !delivered.guides.motion_ready,
            "an unproven dense plane on a source cut remains unavailable");
      continue;
    }
    const auto m = read_field(delivered.guides.motion), confidence = read_field(delivered.guides.confidence);
    const auto point = [&](UINT x, Vector displacement, bool trusted) {
      const size_t i = size_t(row) * info.width + x;
      return !std::memcmp(m.data() + i * sizeof(Vector), displacement.data(), sizeof(Vector))
          && confidence[i * 2] == 0 && confidence[i * 2 + 1] == (trusted ? 0x3c : 0);
    };
    Check(delivered.reset == cut && point(48, {}, true) && point(80, cut && masked ? Vector{} : UV, !cut || !masked) && point(112, UV, true)
              && ((with_depth && !cut) || point(16, {}, !masked)),
          "mask distinguishes static from blank and preserves reconstructed and real motion without re-decoding");
    if (cut) {
      const auto d = read_field(delivered.guides.depth);
      Check(delivered.discovered_motion && delivered.discovered_depth
                && (!dense_contract || (turn == 3 ? delivered.raster_jitter_uv == std::array{.125f, 0.f}
                    : !delivered.raster_jitter_uv))
                && d.size() == vectors.size() * 2 && d[0] == 0 && d[1] == 0x39,
            "a source cut keeps current object guides and actual depth without carrying the previous camera");
    }
  }
  // Local inputs are destroyed before the earlier-declared producer. Drain
  // its tail and the same direct queue before leaving the fixture.
  producer.WaitForRetirement();
  gpu.Submit();
  std::cout << "PASS " << evidence << " Carrier current masked and dense motion on reset, with independent phase and depth\n";
  std::cout << "PASS " << evidence << " Carrier motion-only, mixed owners, jitter, active extent and read completion\n";
  std::cout << "PASS " << evidence << " Carrier early and late scene reprojection from a single depth read\n";
  std::cout << "PASS " << evidence << " Carrier R16/R32 near-one normalization, source release and same-frame motion supplement\n";
}

// Run the same three-band picture input as scene_composition_dx12_tests
// through the real companion and final shared guide shader, not just the
// composer field. Make covered UVs deliberately disagree with the picture.
void CheckMaskedPictureNormalization(d3d12_test::Gpu& gpu, backend::Shader shader,
                                     const auto& read_field, const char* evidence) {
  namespace discovery = renodx::addons::dlss5::scene_feed;
  using namespace DirectX::PackedVector;
  constexpr UINT width = 512, height = 384;
  constexpr int moves[] = {0, 4, 12};
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  using Vector = std::array<HALF, 2>;
  auto color = gpu.Texture(width, height);
  auto motion = gpu.Texture(width, height, DXGI_FORMAT_R16G16_FLOAT);
  auto coverage = gpu.Texture(width, height, DXGI_FORMAT_R8_UINT);
  auto color_transfer = gpu.CreateTextureTransfer(color.Get());
  auto motion_transfer = gpu.CreateTextureTransfer(motion.Get());
  auto coverage_transfer = gpu.CreateTextureTransfer(coverage.Get());
  std::vector<uint32_t> picture(width * height);
  std::vector<Vector> original(picture.size());
  std::vector<uint8_t> mask(picture.size());
  const Vector moving{XMConvertFloatToHalf(.125f), 0};
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width / 2; ++x) {
      const auto i = y * width + x;
      // Both game(2) and reconstructed(1) can carry a stationary zero.
      mask[i] = x < width / 4 ? 2 : 1;
      original[i] = x < width / 4 ? moving : Vector{};
    }
  }
  gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.UploadTexture(motion.Get(), motion_transfer, reinterpret_cast<const uint8_t*>(original.data()),
                    original.size() * sizeof(Vector), width * sizeof(Vector));
  gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, read);
  gpu.Transition(coverage.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.UploadTexture(coverage.Get(), coverage_transfer, mask.data(), mask.size(), width);
  gpu.Transition(coverage.Get(), D3D12_RESOURCE_STATE_COPY_DEST, read);
  gpu.Submit();

  GuideSubmission producer;
  backend::client::Delivery delivered;
  GuideSubmission::ReadPoint completion;
  GuideSubmission::NativeStates states;
  states.coverage = coverage.Get();
  const bool initial_layers = discovery::picture_layers.exchange(true);
  Check(discovery::Enabled(), "fixture uses the active Scene Feed consumer");
  const auto send = [&](uint64_t sequence, int step, bool reset, bool layers) {
    discovery::picture_layers.store(layers);
    for (UINT y = 0; y < height; ++y) {
      for (UINT x = 0; x < width; ++x) {
        const uint32_t column = uint32_t(int(x) - moves[y / (height / 3)] * step + (1 << 20)) / 10;
        const uint32_t row = uint32_t(int(y) + (1 << 20)) / 10;
        uint32_t hash = (column * 0x9E3779B1u) ^ (row * 0x85EBCA77u);
        hash ^= hash >> 15;
        hash *= 0x2C1B3C6Du;
        hash ^= hash >> 12;
        hash *= 0x297A2D39u;
        hash ^= hash >> 15;
        picture[y * width + x] = 0xFF000000u | (uint32_t(24u + hash % 208u) * 0x010101u);
      }
    }
    gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(color.Get(), color_transfer, reinterpret_cast<const uint8_t*>(picture.data()),
                      picture.size() * sizeof(uint32_t), width * sizeof(uint32_t));
    gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit();
    backend::FrameDx12 frame{.color = color.Get(), .source_generation = 45, .source_sequence = sequence,
        .reset = reset, .native_motion = motion.Get(), .want_estimated_depth = false};
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto requests = discovery::refinements.masked_compositions.load();
    const auto bindings = discovery::refinements.layered_bindings.load();
#endif
    Check(producer.Submit(gpu.queue.Get(), frame, shader, &delivered, nullptr, 0, nullptr, {}, nullptr, nullptr,
              {}, nullptr, &completion, false, false, backend::DepthPolicy::FIXED_PLANE, false, false, true, &states)
              && completion && delivered.HasGuides(frame.source_generation, sequence) && delivered.SuppliedMotion()
              && !delivered.SuppliedDepth() && !delivered.guides.depth_ready && !delivered.guides.depth,
          "same-frame real masked guide consumer without a manufactured depth plane");
    Wait(completion);
    const bool filled = layers && !reset && sequence > 1;
    Check(delivered.reconstructed_motion == filled && !delivered.picture_motion,
          "retain the hybrid motion origin instead of classifying covered pixels as pure picture");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(discovery::refinements.masked_compositions.load() == requests + filled,
          "final masked composition counter advances only when usable");
    if (step == 3 && filled) {
      Check(discovery::refinements.layered_bindings.load() == bindings + 1,
            "actual PictureLayers reaches the consumer");
    }
#endif
    const auto m = read_field(delivered.guides.motion);
    const auto confidence = read_field(delivered.guides.confidence);
    Check(m.size() == original.size() * sizeof(Vector) && confidence.size() == original.size() * sizeof(HALF),
          "full final motion and confidence textures");
    for (const UINT y : {64u, 192u, 320u}) {
      for (const UINT x : {64u, 192u, 448u}) {
        const size_t i = size_t(y) * width + x;
        Vector uv{};
        HALF trusted{};
        std::memcpy(uv.data(), m.data() + i * sizeof(Vector), sizeof(Vector));
        std::memcpy(&trusted, confidence.data() + i * sizeof(HALF), sizeof(HALF));
        if (x < width / 2) {
          Check(uv == original[i] && trusted == XMConvertFloatToHalf(1.f),
                "final RT retains original current moving and stationary covered bits");
        } else if (!filled) {
          Check(uv == Vector{} && !trusted, "disabled or reset uses no invented hole motion");
        } else if (step == 3) {
          const float dx = XMConvertHalfToFloat(uv[0]), dy = XMConvertHalfToFloat(uv[1]);
          Check(std::abs(dx * width + float(moves[y / (height / 3)])) < .1f
                    && std::abs(dy * height) < .1f,
                "final merged hole receives the actual layered picture field in UV");
          Check(trusted == XMConvertFloatToHalf((dx != 0.f || dy != 0.f) ? 1.f : 0.f),
                "confidence follows the actual fitted hole rather than an absent game sample");
        }
      }
    }
  };
  for (int step = 0; step < 4; ++step) send(1 + step, step, step == 0, true);
  send(5, 4, false, false);
  send(6, 0, true, true);
  discovery::picture_layers.store(initial_layers);
  producer.WaitForRetirement();
  gpu.Submit();
  std::cout << "PASS " << evidence << " final masked PictureLayers (M/no D) covered and hole pixels, off and reset\n";
}

void CheckCompletedSourceRetirement() {
  d3d12_test::Gpu gpu;
  CheckDeferredNvof(gpu);
  CheckEarlySceneDepth(gpu);
  auto done_color = gpu.Texture(32, 32, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto pending_color = gpu.Texture(32, 32, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto protected_motion = gpu.Texture(32, 32, DXGI_FORMAT_R16G16_FLOAT);
  ComPtr<ID3D12Fence> direct, upload;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&direct)))
        && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&upload))), "real fence setup");
  backend::dx12::NvofMotionStage nvof;
  nvof.upload_fence = upload;
  nvof.conversions[0].source = done_color;
  nvof.conversions[0].value = 1;
  nvof.conversions[1].source = pending_color;
  nvof.conversions[1].value = 2;
  auto context = std::make_shared<backend::client::Dx12Context>(gpu.device.Get(),32,32,
      DXGI_FORMAT_R8G8B8A8_UNORM,backend::Shader{});
  context->module=std::make_shared<backend::client::Module>();
  context->module->destroy=+[](void*) noexcept {};
  context->module->release_completed_nvof_sources=+[](void* pointer) noexcept {
    static_cast<backend::dx12::NvofMotionStage*>(pointer)->ReleaseCompletedSources();
  };
  context->native=&nvof;
  backend::client::Delivery delivery;
  delivery.context=context;
  GuideSubmission submission;
  submission.device=gpu.device;
  submission.queue=gpu.queue;
  submission.fence=direct;
  submission.submitted=submission.signaled=2;
  for (unsigned i=0;i<2;++i) submission.slots[i]=std::make_unique<GuideSubmission::Slot>();
  auto& submitted=*submission.slots[0];
  auto& pending=*submission.slots[1];
  submitted.inputs[0]=done_color;
  submitted.inputs[1]=protected_motion;
  submitted.fence_value=1;
  pending.inputs[0]=pending_color;
  pending.fence_value=2;
  Check(SUCCEEDED(direct->Signal(1)) && SUCCEEDED(upload->Signal(1)),"complete only first DIRECT and upload dependency");
  submission.ReleaseCompletedSourceColors(delivery);
  Check(submitted.inputs[0]==nullptr && nvof.conversions[0].source==nullptr,
       "without DLAA, release completed guide and upload source");
  Check(pending.inputs[0]!=nullptr && nvof.conversions[1].source!=nullptr
        && submitted.inputs[1]==protected_motion && delivery.context==context,
        "unfinished DIRECT, upload or non-colour owner stays intact");
  Check(SUCCEEDED(direct->Signal(2)) && SUCCEEDED(upload->Signal(2)),
       "complete the remaining actual fence versions");
  submission.ReleaseCompletedSourceColors(delivery);
  Check(pending.inputs[0]==nullptr && nvof.conversions[1].source==nullptr
        && submitted.inputs[1]==protected_motion,"release only after real fence completion");
  std::cout << "Resize reference retirement passed: actual DIRECT and NVOF fences; no DLAA; non-colour preserved\n";
}

}  // namespace

int wmain(int argc, wchar_t** argv) try {
  using namespace renodx::addons::dlss5::native_guide_queue;
  GuideReadPacket frontend_packet;
  frontend_packet.frontend = 7;
  frontend_packet.buffer_generation = 3;
  Check(!frontend_packet.HasCurrentFrontend(), "unregistered guide frontend cannot publish a reader");
  auto frontend_lease = std::make_shared<GuideFrontend>(7, 3);
  frontend_packet.frontend_owner = frontend_lease;
  Check(frontend_packet.HasCurrentFrontend(), "guide submission accepts the current independent frontend generation");
  frontend_packet.buffer_generation = 2;
  Check(!frontend_packet.HasCurrentFrontend(), "old packet does not belong to the current buffer generation");
  frontend_packet.buffer_generation = 3;
  frontend_lease->current.store(false);
  Check(!frontend_packet.HasCurrentFrontend(), "frontend retired while a packet still exists");
  frontend_lease = std::make_shared<GuideFrontend>(7, 3);
  Check(!frontend_packet.HasCurrentFrontend(), "recycled handle and generation cannot revive an old packet");
  const bool nvof_case = argc == 5 && std::wstring_view(argv[1]) == L"--nvof-supplement";
  const bool resolved_hardware = argc == 4 && std::wstring_view(argv[1]) == L"--resolved-depth-hardware";
  if (!nvof_case && !resolved_hardware && argc != 1 && (argc != 4 || std::wstring_view(argv[1]) != L"--resolved-depth")) {
    std::cerr << "usage: temporal_guide_submission_tests [--resolved-depth[-hardware] <companion.dll> <guides.cso>"
                 " | --nvof-supplement <companion.dll> <guides.cso> <nvof.cso>]\n";
    return 2;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  std::cout << "Guide submission fixture mode: DEV\n";
  {
    namespace bridge = renodx::addons::dlss5::bridge;
    namespace db = renodx::addons::dlss5::scene_feed::database;
    bridge::SceneRuleDelivery delivery;
    auto& source = delivery.layers.sample.delivery.scene.depth;
    source.key = {1, 22, 3};
    delivery.decoder = {71, DXGI_FORMAT_R16G16_FLOAT, db::RuleUse::Method::DECODE, db::Source::SHARED, true};
    {
      const bridge::DepthScope scope(delivery);
      Check(bridge::CurrentSceneLayer(source.key) == &delivery.layers
                && bridge::CurrentSceneDecoder(source) == delivery.decoder, "same Present scope and old layer prefix");
      auto alternate = source;
      Check(!bridge::CurrentSceneDecoder(alternate).layout, "same sequence, different resource owner");
      {
        const bridge::DepthScope earlier(delivery.layers);
        Check(!bridge::CurrentSceneDecoder(source).layout, "older Carrier exposes no decoder");
      }
      Check(bridge::CurrentSceneDecoder(source) == delivery.decoder, "restore nested Carrier scope");
    }
    Check(!bridge::CurrentSceneDecoder(source).layout, "retired Carrier scope");
  }
#else
  std::cout << "Guide submission fixture mode: ordinary\n";
#endif
  ComPtr<ID3D12Debug> debug;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
    debug->EnableDebugLayer();
  }
  if (argc == 1) CheckCompletedSourceRetirement();
  if (argc == 4 || nvof_case) {
    d3d12_test::Gpu gpu(nvof_case || resolved_hardware);
    const char* const evidence = resolved_hardware ? "NATIVE_GPU" : "WARP";
    std::ifstream shader_file(std::filesystem::path(argv[3]), std::ios::binary);
    const std::vector<uint8_t> shader((std::istreambuf_iterator<char>(shader_file)), {});
    Check(!shader.empty(), "read production guide shader");
    std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> module(
        LoadLibraryExW(argv[2], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS),
        &FreeLibrary);
    Check(module != nullptr, "load production temporal companion");
    const auto create = reinterpret_cast<backend::CreateDx12Fn>(GetProcAddress(module.get(), "NexusTemporalCreateDx12"));
    const auto destroy = reinterpret_cast<backend::DestroyDx12Fn>(GetProcAddress(module.get(), "NexusTemporalDestroyDx12"));
    const auto legacy = reinterpret_cast<backend::RecordSharedGuidesDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalRecordSharedGuidesDx12"));
    const auto resolved = reinterpret_cast<backend::RecordSharedGuidesDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalRecordResolvedGuidesDx12"));
    const auto coverage = reinterpret_cast<backend::ReadDepthCoverageDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalReadDepthCoverageDx12"));
    Check(create && destroy && legacy && resolved && coverage, "require legacy and resolved companion exports");
    if (nvof_case) {
      std::ifstream nvof_file(std::filesystem::path(argv[4]), std::ios::binary);
      const std::vector<uint8_t> flow((std::istreambuf_iterator<char>(nvof_file)), {});
      auto api = std::make_shared<backend::client::Module>();
      api->create = create;
      api->record_shared_guides = resolved;
      api->record_scene_guides = reinterpret_cast<backend::RecordSceneGuidesDx12Fn>(
          GetProcAddress(module.get(), "NexusTemporalRecordSceneGuidesDx12"));
      Check(api->record_scene_guides != nullptr, "require the scene companion for NVOF recovery");
      api->commit = reinterpret_cast<backend::CommitDx12Fn>(GetProcAddress(module.get(), "NexusTemporalCommitDx12"));
      api->stage_nvof_tuned = reinterpret_cast<backend::StageNvofTunedDx12Fn>(
          GetProcAddress(module.get(), "NexusTemporalStageNvofTunedDx12"));
      api->discard_nvof = reinterpret_cast<backend::DiscardNvofDx12Fn>(
          GetProcAddress(module.get(), "NexusTemporalDiscardNvofDx12"));
      api->destroy = destroy;
      Check(!flow.empty() && api->stage_nvof_tuned && api->discard_nvof && api->commit, "require production NVOF support");
      const auto saved = std::exchange(backend::client::modules.current, api);
      auto color = gpu.Texture(640, 360);
      auto motion = gpu.Texture(640, 360, DXGI_FORMAT_R16G16_FLOAT);
      auto depth = gpu.Texture(640, 360, DXGI_FORMAT_R32_FLOAT);
      gpu.Write(color.Get(), 0x77);
      gpu.Write(motion.Get(), 0x34);
      gpu.Write(depth.Get(), 0);
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COMMON, read);
      gpu.Transition(depth.Get(), D3D12_RESOURCE_STATE_COMMON, read);
      gpu.Submit();
      GuideSubmission producer;
      backend::client::Delivery delivered;
      const GuideSubmission::NativeStates states;
      const auto send = [&](uint64_t sequence, bool m, bool d, bool reset = false,
                            const backend::SceneMotionDx12* scene = nullptr) {
        backend::FrameDx12 frame{.color = color.Get(), .source_generation = 7, .source_sequence = sequence,
            .reset = reset, .native_motion = m ? motion.Get() : nullptr, .native_depth = d ? depth.Get() : nullptr};
        const backend::NvofOptionDx12 stage{.shader = {.data = flow.data(), .size = flow.size()}};
        GuideSubmission::ReadPoint point;
        const bool late = delivered.HasGuides(7, sequence);
        Check(producer.Submit(gpu.queue.Get(), frame, {.data = shader.data(), .size = shader.size()}, &delivered,
                  nullptr, 0, nullptr, m ? backend::NvofOptionDx12{} : stage, nullptr, nullptr, {}, nullptr, &point,
                  false, false, backend::DepthPolicy::FIXED_PLANE, false, false, late, late ? &states : nullptr,
                  nullptr, false, {}, false, scene)
                  && point && delivered.HasGuides(7, sequence),
              scene ? "reconstruct camera motion on the estimator owner" :
              late ? "submit late native motion on the NVOF frame" :
              !m ? "submit early depth and start NVOF" : "submit ordinary native motion and depth");
        Wait(point);
      };
      send(1, true, true);
      send(2, true, true);
      Check(delivered.HasSuppliedGuides(7, 2), "prime two continuous native frames");
      send(3, false, true);
      const auto flow_ready = [&] {
        return delivered.SuppliedDepth() && delivered.nvof.result == backend::Result::READY
            && delivered.motion_source == backend::MotionSourceDx12::NV_ESTIMATED && delivered.guides.motion_ready
            && delivered.guides.motion && !delivered.SuppliedMotion();
      };
      Check(flow_ready(), "the committed native color supplies the first NVOF reference on a depth-only turn");
      const auto early = delivered;
      send(3, true, false);
      Check(delivered.HasSuppliedGuides(7, 3) && delivered.guides.depth == early.guides.depth
                && delivered.guides.dispatched_sources == early.guides.dispatched_sources
                && delivered.fence == early.fence && delivered.value > early.value,
            "late SDK motion survives NVOF startup without redoing the source");
      auto transfer = gpu.CreateTextureTransfer(delivered.guides.motion);
      gpu.Transition(delivered.guides.motion, read, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(delivered.guides.motion, transfer);
      gpu.Transition(delivered.guides.motion, D3D12_RESOURCE_STATE_COPY_SOURCE, read);
      gpu.Submit();
      const auto pixels = gpu.ReadTexture(transfer);
      Check(pixels[0] == 0x34 && pixels[1] == 0x34, "the normalized GPU field contains the late game vector");
      send(4, true, true);
      Check(delivered.HasSuppliedGuides(7, 4), "native motion survives NVOF shutdown");
      send(5, true, true, true);
      Check(!delivered.SuppliedMotion() && delivered.SuppliedDepth(), "a real game reset still invalidates motion");
      const auto warming = [&] {
        return delivered.SuppliedDepth() && delivered.nvof.result == backend::Result::WARMING
            && !delivered.guides.motion_ready;
      };
      send(6, true, true);
      send(7, false, true, true);
      Check(warming(), "a reset does not inherit the previous color");
      send(8, true, true);
      send(10, false, true);
      Check(warming(), "a skipped application source does not synthesize S-1");
      const auto commit = std::exchange(api->commit, +[](void*, const backend::SubmittedDx12*) noexcept {});
      send(11, true, true);
      api->commit = commit;
      send(12, false, true);
      Check(warming(), "a recording without its producer receipt cannot seed optical flow");
      send(13, true, true);
      send(14, false, true);
      Check(flow_ready(), "native to NVOF recovery also works after a reset and slot rotation");
      send(15, false, true);
      Check(flow_ready(), "the next NVOF turn retains its real adjacent luma history");

      // The Carrier can reconstruct M for just one turn from D and a camera.
      // Keep the estimator request enabled, as in the real submission path.
      backend::SceneMotionDx12 scene;
      const float transform[16]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, .125f, 0, 0, 1};
      Check(::scene_feed::live_policy::UnrealCamera(transform, scene.camera), "prepare camera-only motion");
      const auto owner = delivered.context;
      send(16, false, true, false, &scene);
      Check(delivered.context == owner && delivered.reconstructed_motion && delivered.SuppliedDepth()
                && delivered.guides.motion_ready && !delivered.HasGameMotion()
                && delivered.nvof.result == backend::Result::UNSUPPORTED,
            "camera reconstruction skips optical flow without replacing its owner");
      send(17, false, true);
      Check(delivered.context == owner && flow_ready(), "NVOF resumes from the camera frame without a neutral turn");
      send(18, false, true, false, &scene);
      send(19, false, true, false, &scene);
      send(20, false, true);
      Check(delivered.context == owner && flow_ready(), "multiple camera frames preserve the last submitted color");
      send(21, false, true, false, &scene);
      send(22, false, true, true);
      Check(warming(), "a real reset after camera reconstruction still requires warmup");
      backend::client::modules.current = saved;
      std::cout << "PASS NATIVE_GPU NVOF startup, same-frame native completion and continuous native recovery\n";
      return 0;
    }

    constexpr uint32_t WIDTH = 256, HEIGHT = 128, LEFT = 3, TOP = 5, ROI_WIDTH = 222, ROI_HEIGHT = 111;
    constexpr auto FORMAT = DXGI_FORMAT_R8G8B8A8_UNORM;
    const backend::CreateDx12 create_info{.device = gpu.device.Get(), .width = WIDTH, .height = HEIGHT,
        .analysis_width = WIDTH, .analysis_height = HEIGHT, .format = FORMAT,
        .guides_shader = {.data = shader.data(), .size = shader.size()}};
    void* raw = nullptr;
    Check(create(&create_info, &raw) == backend::Result::READY && raw != nullptr, "create guide context without a model");
    const std::unique_ptr<void, backend::DestroyDx12Fn> context(raw, destroy);
    auto color = gpu.Texture(WIDTH, HEIGHT, FORMAT);
    auto motion = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R16G16_FLOAT);
    gpu.Write(color.Get(), 0x7f);
    gpu.Write(motion.Get(), 0);
    gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Submit();

    using backend::DepthPolicy;
    using backend::DepthCoverage;
    backend::FrameDx12 frame{.commands = gpu.list.Get(), .color = color.Get(),
        .source_generation = 1, .native_motion = motion.Get(), .visible_x = LEFT, .visible_y = TOP,
        .visible_width = ROI_WIDTH, .visible_height = ROI_HEIGHT};
    // Both exports now share the plane fallback. The caller must be able to
    // decline it without losing valid motion, including on the legacy ABI.
    for (const auto record : {legacy, legacy, resolved}) {
      ++frame.source_sequence;
      frame.want_estimated_depth = false;
      backend::OutputDx12 delivered{};
      backend::MotionSourceDx12 origin{};
      backend::AmdFlowReceiptDx12 receipt{};
      backend::StandaloneDepthPrefixDx12 prefix{.owner = gpu.queue.Get()};
      const auto result = record(context.get(), &frame, backend::AmdFlowRefinement::STANDARD,
                                 &delivered, &origin, &receipt, &prefix, DepthPolicy::FIXED_PLANE);
      if (frame.source_sequence == 1) {
        Check(result == backend::Result::WARMING && !delivered.motion_ready, "no motion before the first history pair");
      } else {
        Check(result == backend::Result::READY && delivered.motion_ready && origin == backend::MotionSourceDx12::NATIVE,
              "declining depth keeps valid native motion");
      }
      Check(!delivered.depth_ready, "unrequested plane stays unavailable");
      gpu.Submit();
    }
    frame.want_estimated_depth = true;
    for (const auto [record, policy] : {std::pair{legacy, DepthPolicy::INTERMITTENT},
             std::pair{resolved, DepthPolicy::INTERMITTENT}, std::pair{resolved, DepthPolicy::EVERY_FRAME},
             std::pair{resolved, DepthPolicy::FIXED_PLANE}}) {
      ++frame.source_sequence;
      backend::OutputDx12 delivered;
      backend::MotionSourceDx12 origin;
      backend::AmdFlowReceiptDx12 receipt{};
      backend::StandaloneDepthPrefixDx12 prefix{.owner = gpu.queue.Get()};
      const auto result = record(context.get(), &frame, backend::AmdFlowRefinement::STANDARD,
                                 &delivered, &origin, &receipt, &prefix, policy);
      Check(result == backend::Result::READY || result == backend::Result::WARMING, "record guides on WARP");
      Check(delivered.motion_ready && origin == backend::MotionSourceDx12::NATIVE,
            "the plane fallback preserves native motion");
      Check(delivered.depth_ready && delivered.depth != nullptr, "resolved depth is available to the ordered reader");
      const auto desc = delivered.depth->GetDesc();
      Check(desc.Format == DXGI_FORMAT_R16_FLOAT && desc.Width == WIDTH && desc.Height == HEIGHT,
            "resolved depth format and extent match the producer contract");
      const auto transfer = gpu.CreateTextureTransfer(delivered.depth);
      // Model an ordered first reader by recording its copy on the producer list.
      gpu.Transition(delivered.depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(delivered.depth, transfer);
      gpu.Transition(delivered.depth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      gpu.Submit();
      Check(coverage(context.get(), &delivered, gpu.fence.Get(), gpu.serial) == DepthCoverage::UNAVAILABLE,
            "raw coverage stays unavailable for a plane without a depth candidate");
      const auto pixels = gpu.ReadTexture(transfer);
      for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
          const bool inside = x >= LEFT && x < LEFT + ROI_WIDTH && y >= TOP && y < TOP + ROI_HEIGHT;
          Check(pixels[(y * WIDTH + x) * 2] == 0 && pixels[(y * WIDTH + x) * 2 + 1] == (inside ? 0x38 : 0),
                "ordered depth read sees R16 0.5 throughout the ROI and zero outside");
        }
      }
    }
    std::cout << "PASS " << evidence << " requested and declined plane fallback on both guide exports, with native motion preserved\n";

    const auto create_native = reinterpret_cast<backend::CreateDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalCreateNativeGuidesDx12"));
    const auto record_native = reinterpret_cast<backend::RecordWithMotionSourceDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalRecordNativeGuidesDx12"));
    Check(create_native && record_native, "require native-only companion exports");
    auto native_info = create_info;
    native_info.normalize_native_depth = true;
    ComPtr<ID3D12InfoQueue> resources;
    if (SUCCEEDED(gpu.device.As(&resources))) {
      D3D12_MESSAGE_ID creation = D3D12_MESSAGE_ID_CREATE_RESOURCE;
      D3D12_INFO_QUEUE_FILTER only_creations{};
      only_creations.AllowList.NumIDs = 1;
      only_creations.AllowList.pIDList = &creation;
      Check(SUCCEEDED(resources->PushEmptyStorageFilter()) && SUCCEEDED(resources->PushRetrievalFilter(&only_creations)),
            "observe D3D12 resource creation without suppressing debug messages");
    }
    const auto allocations = [&]() -> UINT64 {
      return resources ? resources->GetNumStoredMessagesAllowedByRetrievalFilter() : 0;
    };
    // The debug queue also stores resource destructions and non-creation
    // messages. Measure a fresh interval rather than an accumulated log.
    if (resources) resources->ClearStoredMessages();
    const auto before_native = allocations();
    void* native_raw = nullptr;
    Check(create_native(&native_info, &native_raw) == backend::Result::READY && native_raw != nullptr,
          "create native guide adaptation context");
    const std::unique_ptr<void, backend::DestroyDx12Fn> native_context(native_raw, destroy);
    const auto native_allocations = allocations() - before_native;
    auto native_motion = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto native_depth = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
    const std::vector<std::array<float, 2>> native_vectors(WIDTH * HEIGHT, std::array{0.5f, -0.5f});
    const std::vector<float> native_depth_values(WIDTH * HEIGHT, 0.25f);
    auto motion_upload = gpu.CreateTextureTransfer(native_motion.Get());
    auto depth_upload = gpu.CreateTextureTransfer(native_depth.Get());
    gpu.UploadTexture(native_motion.Get(), motion_upload, reinterpret_cast<const uint8_t*>(native_vectors.data()),
                      native_vectors.size() * sizeof(native_vectors.front()), WIDTH * sizeof(native_vectors.front()));
    gpu.UploadTexture(native_depth.Get(), depth_upload, reinterpret_cast<const uint8_t*>(native_depth_values.data()),
                      native_depth_values.size() * sizeof(float), WIDTH * sizeof(float));
    gpu.Transition(native_motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Transition(native_depth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Submit();

    backend::FrameDx12 native_frame{.commands = gpu.list.Get(), .color = color.Get(), .source_generation = 2,
        .motion_to_uv_x = 0.5f, .native_depth_inverted = false, .want_estimated_depth = true};
    for (const auto [has_motion, has_depth] : {std::pair{false, true}, std::pair{true, false}, std::pair{true, true}}) {
      ++native_frame.source_sequence;
      native_frame.native_motion = (has_motion ? native_motion.Get() : nullptr);
      native_frame.native_depth = (has_depth ? native_depth.Get() : nullptr);
      backend::OutputDx12 delivered;
      backend::MotionSourceDx12 origin;
      const auto result = record_native(native_context.get(), &native_frame, &delivered, &origin);
      Check(result == (has_motion ? backend::Result::READY : backend::Result::WARMING)
                && delivered.dispatched_sources == 0,
            "native recording adapts available inputs without estimator dispatch");
      Check(delivered.motion_ready == has_motion && (delivered.motion != nullptr) == has_motion
                && origin == (has_motion ? backend::MotionSourceDx12::NATIVE : backend::MotionSourceDx12::UNAVAILABLE),
            "native-only motion preserves provenance or remains unavailable");
      Check(delivered.depth_ready == has_depth && (delivered.depth != nullptr) == has_depth,
            "native-only depth remains independently available");

      const auto read = [&](ID3D12Resource* field, DXGI_FORMAT format) {
        Check(field->GetDesc().Format == format, "native guide has the required output format");
        auto transfer = gpu.CreateTextureTransfer(field);
        gpu.Transition(field, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(field, transfer);
        gpu.Transition(field, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        return transfer;
      };
      const auto adapted_motion = (has_motion ? std::optional{read(delivered.motion, DXGI_FORMAT_R16G16_FLOAT)} : std::nullopt);
      const auto adapted_depth = (has_depth ? std::optional{read(delivered.depth, DXGI_FORMAT_R16_FLOAT)} : std::nullopt);
      gpu.Submit();
      if (adapted_motion) {
        const auto pixels = gpu.ReadTexture(*adapted_motion);
        for (size_t i = 0; i < pixels.size(); i += 4) {
          Check(pixels[i] == 0 && pixels[i + 1] == 0x34 && pixels[i + 2] == 0 && pixels[i + 3] == 0xb8,
                "ordered motion read sees scaled half-float UV displacement");
        }
      }
      if (adapted_depth) {
        const auto pixels = gpu.ReadTexture(*adapted_depth);
        for (size_t i = 0; i < pixels.size(); i += 2) {
          Check(pixels[i] == 0 && pixels[i + 1] == 0x3a, "ordered depth read sees inverted half-float native depth");
        }
      }
    }
    std::cout << "PASS " << evidence << " native-only capture adaptation for D only, M only and both\n";

    // Exercise the ordinary shared-guide entry with an estimated motion field,
    // a private depth input, both conventions and a return to the plane.
    const auto commit_mixed = reinterpret_cast<backend::CommitDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalCommitDx12"));
    Check(commit_mixed != nullptr, "real mixed guides require the companion submission receipt");
    {
      auto api = std::make_shared<backend::client::Module>();
      api->create = create;
      api->create_native_guides = create_native;
      api->record_shared_guides = resolved;
      api->record_native_guides = record_native;
      api->commit = commit_mixed;
      api->destroy = destroy;
      const auto saved = std::exchange(backend::client::modules.current, api);
      const GuideSubmission::NativeStates states;
      const auto read_field = [&](ID3D12Resource* field) {
        auto copy = gpu.CreateTextureTransfer(field);
        gpu.Transition(field, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(field, copy);
        gpu.Transition(field, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        gpu.Submit();
        return gpu.ReadTexture(copy);
      };
      // The middle half of this allocation is a bottom-up depth image.
      // Sampling across its top or bottom edge would leak the zero padding.
      auto rows = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
      auto row_upload = gpu.CreateTextureTransfer(rows.Get());
      std::vector<float> z(WIDTH * HEIGHT);
      std::fill_n(z.begin() + z.size() / 4, z.size() / 4, .125f);
      std::fill_n(z.begin() + z.size() / 2, z.size() / 4, .5f);
      gpu.UploadTexture(rows.Get(), row_upload, reinterpret_cast<const uint8_t*>(z.data()), z.size() * sizeof(float), WIDTH * sizeof(float));
      gpu.Transition(rows.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      gpu.Submit();
      for (const bool reversed : {false, true}) {
        auto turned = native_frame;
        turned.source_sequence = ++native_frame.source_sequence;
        turned.native_depth = rows.Get();
        turned.depth_view_offset_y = .25f;
        turned.depth_view_scale_y = -.5f;
        turned.native_depth_inverted = reversed;
        backend::OutputDx12 fields;
        backend::MotionSourceDx12 origin;
        Check(record_native(native_context.get(), &turned, &fields, &origin) == backend::Result::READY
                  && fields.motion_ready && fields.depth_ready && origin == backend::MotionSourceDx12::NATIVE,
              "a mirrored depth viewport keeps independent SDK motion");
        const auto pixels = read_field(fields.depth);
        Check(pixels.size() == WIDTH * HEIGHT * 2 && pixels[0] == 0 && pixels[1] == 0x38
                  && pixels[pixels.size() - 2] == 0 && pixels.back() == (reversed ? 0x30 : 0x3b),
              "the active rows turn exactly once, independently of Z");
      }
      std::cout << "PASS " << evidence << " mirrored depth viewport and independent native motion\n";
      api->record_scene_guides = reinterpret_cast<backend::RecordSceneGuidesDx12Fn>(
          GetProcAddress(module.get(), "NexusTemporalRecordSceneGuidesDx12"));
      Check(api->record_scene_guides != nullptr, "require the optional scene companion export for this test");
      {
        GuideSubmission producer;
        backend::client::Delivery delivered;
        GuideSubmission::ReadPoint read;
        backend::FrameDx12 source{.color = color.Get(), .source_generation = 8, .source_sequence = 1,
            .native_depth = native_depth.Get(), .native_depth_inverted = false};
        const auto send = [&](const backend::SceneMotionDx12* scene, bool only_native = true) {
          return producer.Submit(gpu.queue.Get(), source, create_info.guides_shader, &delivered,
              nullptr, 0, nullptr, {}, nullptr, nullptr, {}, nullptr, &read, false, false,
              DepthPolicy::FIXED_PLANE, false, false, only_native, &states, nullptr, false, {}, false, scene);
        };
        const auto half = [](const std::vector<uint8_t>& data, size_t index) {
          uint16_t bits;
          std::memcpy(&bits, data.data() + index * sizeof(bits), sizeof(bits));
          return DirectX::PackedVector::XMConvertHalfToFloat(bits);
        };
        backend::SceneMotionDx12 scene;
        // Positive homogeneous scale, with depth-dependent X and Y displacement.
        const float clip_to_previous[16]{2, 0, 0, 0, 0, 2, 0, 0, .5f, -1, 2, 0, 0, 0, 0, 2};
        Check(::scene_feed::live_policy::UnrealCamera(clip_to_previous, scene.camera), "normalize UE4 clip columns");
        Check(send(&scene) && read && delivered.discovered_depth && !delivered.reconstructed_motion
                  && delivered.SuppliedDepth() && !delivered.SuppliedMotion(),
              "a camera without a predecessor supplies only D");
        Wait(read);
        ++source.source_sequence;
        Check(send(nullptr) && read && delivered.SuppliedDepth() && !delivered.SuppliedMotion(), "submit native D first");
        const auto early = delivered;
        Check(send(&scene) && read && read.value > early.value && delivered.HasSuppliedGuides(8, 2)
                  && delivered.reconstructed_motion && !delivered.HasNativeMotion() && !delivered.discovered_depth
                  && delivered.guides.depth == early.guides.depth && delivered.guides.source_color == early.guides.source_color
                  && !delivered.raster_jitter_uv && !delivered.guides.dispatched_sources,
              "camera-only motion completes the same frame without replacing native D or inventing phase");
        Wait(read);
        const auto camera = read_field(delivered.guides.motion);
        Check(half(camera, 0) == .03125f && half(camera, 1) == .0625f && half(read_field(early.guides.depth), 0) == .75f,
              "reproject raw t17 Z=0.25 and retain near-one normalized D=0.75");
        const auto complete = delivered.value;
        Check(send(&scene) && !read && delivered.value == complete, "a complete delivery requires no re-read");

        ++source.source_sequence;
        auto sdk = states;
        sdk.depth_camera = scene;
        Check(producer.Submit(gpu.queue.Get(), source, create_info.guides_shader, &delivered,
                  nullptr, 0, nullptr, {}, nullptr, nullptr, {}, nullptr, &read, false, false,
                  DepthPolicy::FIXED_PLANE, false, false, true, &sdk)
                  && read && delivered.reconstructed_motion && !delivered.discovered_depth && delivered.SuppliedDepth(),
              "an SDK depth and its transform keep separate M and D origins");
        Wait(read);
        const auto sdk_depth = delivered.guides.depth;
        const auto projected = read_field(delivered.guides.motion);
        Check(half(projected, 0) == .03125f && half(projected, 1) == .0625f && half(read_field(sdk_depth), 0) == .75f,
              "the SDK camera consumes the original raw depth, exactly once before near-one normalization");
        source.native_motion = native_motion.Get();
        Check(send(nullptr) && read && delivered.HasGameMotion() && delivered.guides.depth == sdk_depth,
              "an actual SDK vector supersedes same-frame camera motion without replacing its depth");
        Wait(read);
        Check(half(read_field(delivered.guides.motion), 0) == .5f, "the late SDK vector wins over projected motion");
        source.native_motion = nullptr;

        auto depth = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32G8X24_TYPELESS, D3D12_RESOURCE_STATE_COPY_DEST);
        std::vector<float> values(WIDTH * HEIGHT, .25f);
        values[1] = values[3] = 2.f;
        auto upload = gpu.CreateTextureTransfer(depth.Get());
        gpu.UploadTexture(depth.Get(), upload, reinterpret_cast<const uint8_t*>(values.data()),
                          values.size() * sizeof(float), WIDTH * sizeof(float));
        gpu.Transition(depth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        gpu.Submit();
        source.native_depth = depth.Get();
        source.motion_view_scale_x = .5f;
        source.motion_view_offset_x = .5f;
        for (const auto [storage, view] : {
                 std::pair{DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_UNORM},
                 std::pair{DXGI_FORMAT_R16G16_TYPELESS, DXGI_FORMAT_R16G16_UNORM},
                 std::pair{DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM},
                 std::pair{DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UNORM}}) {
          const unsigned channels = view == DXGI_FORMAT_R16G16_UNORM ? 2u : 4u;
          auto velocity = gpu.Texture(2 * WIDTH, HEIGHT, storage, D3D12_RESOURCE_STATE_COPY_DEST);
          std::vector<uint16_t> pixels(2 * WIDTH * HEIGHT * channels);
          pixels[(WIDTH + 1) * channels] = 49118;
          pixels[(WIDTH + 1) * channels + 1] = 40943;
          pixels[(WIDTH + 2) * channels] = pixels[(WIDTH + 2) * channels + 1] = 32767;
          auto transfer = gpu.CreateTextureTransfer(velocity.Get());
          gpu.UploadTexture(velocity.Get(), transfer, reinterpret_cast<const uint8_t*>(pixels.data()),
                            pixels.size() * sizeof(uint16_t), 2 * WIDTH * channels * sizeof(uint16_t));
          gpu.Transition(velocity.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          gpu.Submit();
          ++source.source_sequence;
          source.native_motion = velocity.Get();
          scene.velocity_format = view;
          Check(send(&scene) && read && delivered.HasSuppliedGuides(8, source.source_sequence)
                    && delivered.discovered_depth && delivered.reconstructed_motion && !delivered.HasNativePair(8, source.source_sequence),
                "typed or typeless packed velocity and raw D produce a reconstructed pair");
          Wait(read);
          const auto m = read_field(delivered.guides.motion);
          Check(half(m, 0) == .03125f && half(m, 1) == .0625f
                    && std::abs(half(m, 2) + .5f) < .001f && std::abs(half(m, 3) - .25f) < .001f
                    && std::abs(half(m, 4)) < .00001f && std::abs(half(m, 5)) < .00001f
                    && half(m, 6) == 0.f && half(m, 7) == 0.f,
                "camera fills holes only, invalid Z preserves packed M, encoded zero stays still, bad holes are neutral");
        }

        ++source.source_sequence;
        source.native_motion = native_motion.Get();
        source.native_depth = nullptr;
        source.motion_view_scale_x = 1.f;
        source.motion_view_offset_x = 0.f;
        scene.velocity_format = DXGI_FORMAT_UNKNOWN;
        Check(send(&scene) && read && delivered.HasNativeMotion(), "an independent dense game M takes precedence");
        const auto supplied = delivered.guides.motion;
        source.native_motion = nullptr;
        source.native_depth = depth.Get();
        scene.velocity_format = DXGI_FORMAT_UNKNOWN;
        Check(send(&scene) && read && delivered.guides.motion == supplied && delivered.HasNativeMotion()
                  && !delivered.reconstructed_motion && delivered.discovered_depth,
              "the independent D read must preserve native M and its provenance");
        Wait(read);
        Check(half(read_field(supplied), 0) == .5f, "the original native motion texture remains untouched");

        ++source.source_sequence;
        source.native_motion = native_motion.Get();
        scene.velocity_format = DXGI_FORMAT_R16G16_UNORM;
        Check(send(&scene) && read && delivered.SuppliedDepth() && !delivered.SuppliedMotion(),
              "a mismatched typed view cannot turn packed input into a dense field");
        Wait(read);
        ++source.source_sequence;
        source.native_motion = nullptr;
        scene.velocity_format = DXGI_FORMAT_UNKNOWN;
        const auto entry = std::exchange(api->record_scene_guides, nullptr);
        Check(send(&scene) && read && delivered.SuppliedDepth() && !delivered.SuppliedMotion(),
              "older ABI 4 companion keeps independent D without decoding UE4 motion");
        Wait(read);
        api->record_scene_guides = entry;

        ++source.source_sequence;
        source.native_motion = native_motion.Get();
        Check(send(nullptr, false) && read, "prime a shared recording context");
        Wait(read);
        source.native_motion = nullptr;
        const backend::SceneMotionDx12 unavailable{};
        for (unsigned i = 0; i < 7; ++i) {
          ++source.source_sequence;
          Check(send(&unavailable, false) && read && delivered.SuppliedDepth() && !delivered.SuppliedMotion()
                    && !delivered.reconstructed_motion, "unavailable camera preserves independent D and flow fallback");
          Wait(read);
        }
        Check(delivered.guides.motion_ready && delivered.motion_source == backend::MotionSourceDx12::AMD_ESTIMATED,
              "the shared recorder still warms optical flow");
        const auto shared = delivered;
        Check(send(&scene) && read && delivered.context == shared.context
                  && delivered.reconstructed_motion && delivered.guides.depth == shared.guides.depth
                  && delivered.guides.dispatched_sources == shared.guides.dispatched_sources,
              "the supplemental native pass reuses the shared recorder without restarting its estimator");
        Wait(read);
        Check(half(read_field(delivered.guides.motion), 0) == .03125f, "the shared turn reads the original t17");
        std::cout << "PASS " << evidence << " UE4 packed velocity and raw-depth camera supplements preserve independent native fields\n";
      }
      for (const bool first_motion : {false, true}) {
        GuideSubmission producer;
        backend::client::Delivery delivered;
        GuideSubmission::ReadPoint read;
        backend::FrameDx12 frame{.color = color.Get(), .source_generation = 7, .source_sequence = 1,
            .native_motion = first_motion ? native_motion.Get() : nullptr,
            .native_depth = first_motion ? nullptr : native_depth.Get(), .motion_to_uv_x = .5f,
            .native_depth_inverted = false, .native_jitter_known = true, .native_jitter_u = .125f};
        const auto send = [&](bool only_native) {
          return producer.Submit(gpu.queue.Get(), frame, create_info.guides_shader, &delivered,
              nullptr, 0, nullptr, {}, nullptr, nullptr, {}, nullptr, &read, false, false,
              DepthPolicy::FIXED_PLANE, false, false, only_native, &states);
        };
        Check(send(!first_motion) && read, "prime the native or shared producer and previous jitter");
        ++frame.source_sequence;
        frame.native_jitter_u = .25f;
        frame.motion_includes_jitter = true;
        Check(send(!first_motion) && read && delivered.HasGuides(7, 2) && !delivered.HasSuppliedGuides(7, 2)
                  && delivered.SuppliedMotion() == first_motion && delivered.SuppliedDepth() != first_motion,
              "a source receipt is not proof of a complete native pair");
        const auto early = delivered;
        const auto first_slot = producer.tail_slot;
        const auto old_reader = producer.ReserveReader(early);
        Check(old_reader != nullptr, "acquire the original guide reader");
        frame.native_motion = native_motion.Get();
        frame.native_depth = native_depth.Get();
        Check(send(true) && read && read.fence == early.fence && read.value > early.value
                  && delivered.HasSuppliedGuides(7, 2) && !delivered.HasNativePair(7, 2)
                  && delivered.guides.source_color == early.guides.source_color
                  && delivered.guides.dispatched_sources == early.guides.dispatched_sources
                  && (first_motion ? delivered.guides.motion == early.guides.motion
                                      && delivered.guides.confidence == early.guides.confidence
                                   : delivered.guides.depth == early.guides.depth),
              "normalize just the late field on a new tail without advancing color or claiming a game pair");
        const auto& slot = *producer.slots[producer.tail_slot];
        Check(slot.inputs[1].Get() == (first_motion ? nullptr : native_motion.Get())
                  && slot.inputs[2].Get() == (first_motion ? native_depth.Get() : nullptr),
              "the old field is absent from the new GPU work");
        const auto new_reader = producer.ReserveReader(delivered);
        Check(new_reader != nullptr, "reserve a distinct reader while the old one still owns its view");
        Wait(read);
        old_reader->Submitted(early.fence.Get(), early.value);
        Check(!producer.slots[first_slot]->ReaderRetired(), "the later consumer still pins the original field");
        const auto m = read_field(delivered.guides.motion);
        const auto d = read_field(delivered.guides.depth);
        Check(m[0] == 0 && m[1] == 0x36 && m[2] == 0 && m[3] == 0xb8 && d[0] == 0 && d[1] == 0x3a,
              "real normalized GPU fields preserve S-1 jitter and reverse depth");
        if (first_motion) {
          const auto plane = read_field(early.guides.depth);
          Check(plane[0] == 0 && plane[1] == 0x38, "the already submitted plane is immutable");
        }
        new_reader->Submitted(gpu.fence.Get(), gpu.serial);
        Check(producer.slots[first_slot]->ReaderRetired(), "retire the inherited field with its final reader");
        const auto value = delivered.value;
        Check(send(true) && !read && delivered.value == value, "a complete replay submits no commands");
        ++frame.source_sequence;
        frame.native_jitter_u = .375f;
        Check(send(!first_motion) && read && delivered.HasSuppliedGuides(7, 3),
              "a supplement does not reset the next real frame");
        Wait(read);
        Check(read_field(delivered.guides.motion)[1] == 0x36, "the next frame sees one jitter advance");

        // Only D carries the measured phase of S. It can arrive first or last.
        ++frame.source_sequence;
        frame.native_motion = first_motion ? native_motion.Get() : nullptr;
        frame.native_depth = first_motion ? nullptr : native_depth.Get();
        frame.motion_includes_jitter = false;
        frame.native_jitter_known = !first_motion;
        frame.native_jitter_u = .25f;
        Check(send(!first_motion) && read, "submit one role with phase available only on depth");
        frame.native_motion = native_motion.Get();
        frame.native_depth = native_depth.Get();
        frame.native_jitter_known = first_motion;
        Check(send(true) && read && delivered.HasSuppliedGuides(7, 4) && delivered.HasGameMotion()
                  && delivered.raster_jitter_uv == std::array{.25f, 0.f}
                  && !delivered.game_motion_phase_known && !delivered.HasNativePair(7, 4),
              "the normalized motion reader gets S phase in either order without an SDK pair stamp");
        Wait(read);
        ++frame.source_sequence;
        frame.motion_includes_jitter = true;
        frame.native_jitter_known = true;
        frame.native_jitter_u = .375f;
        Check(send(!first_motion) && read && delivered.HasSuppliedGuides(7, 5),
              "S+1 jittered motion can use the phase delivered with S depth");
        Wait(read);
        Check(read_field(delivered.guides.motion)[1] == 0x36, "subtract the measured phase exactly once in either arrival order");
      }
      api->record_scene_compose_options = reinterpret_cast<backend::RecordSceneComposeOptionsDx12Fn>(
          GetProcAddress(module.get(), "NexusTemporalRecordSceneComposeOptionsDx12"));
      api->submit_scene_compose = reinterpret_cast<backend::SubmitSceneComposeDx12Fn>(
          GetProcAddress(module.get(), "NexusTemporalSubmitSceneComposeDx12"));
      api->record_current_guides = reinterpret_cast<backend::RecordCurrentGuidesDx12Fn>(
          GetProcAddress(module.get(), "NexusTemporalRecordCurrentGuidesDx12"));
      Check(api->record_scene_compose_options && api->submit_scene_compose && api->record_current_guides,
            "require Carrier mask and current-motion capable companion");
      CheckCarrierNormalization(gpu, create_info, color.Get(), native_motion.Get(), native_depth.Get(), read_field, evidence);
      CheckMaskedPictureNormalization(gpu, create_info.guides_shader, read_field, evidence);
      backend::client::modules.current = saved;
      std::cout << "PASS " << evidence << " same-source native guide completion and independent reader retirement\n";
    }
    {
      backend::OutputDx12 rejected;
      backend::MotionSourceDx12 source;
      backend::AmdFlowReceiptDx12 receipt{};
      Check(resolved(native_context.get(), &native_frame, backend::AmdFlowRefinement::STANDARD,
                     &rejected, &source, &receipt, nullptr, DepthPolicy::FIXED_PLANE) == backend::Result::UNSUPPORTED,
            "a native-only game context cannot be promoted to estimation, even on replay");
    }
    void* mixed_raw = nullptr;
    Check(create(&native_info, &mixed_raw) == backend::Result::READY && mixed_raw != nullptr,
          "create an estimating context with native depth normalization");
    const std::unique_ptr<void, backend::DestroyDx12Fn> mixed(mixed_raw, destroy);
    // Match the non-DSV private snapshot. The companion must create the
    // R32_FLOAT_X8X24_TYPELESS SRV and consume depth from plane zero.
    auto packed = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32G8X24_TYPELESS, D3D12_RESOURCE_STATE_COPY_DEST);
    auto packed_upload = gpu.CreateTextureTransfer(packed.Get());
    const std::vector<float> packed_values(WIDTH * HEIGHT, .125f);
    gpu.UploadTexture(packed.Get(), packed_upload, reinterpret_cast<const uint8_t*>(packed_values.data()),
                      packed_values.size() * sizeof(float), WIDTH * sizeof(float));
    gpu.Transition(packed.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Submit();
    backend::FrameDx12 ordinary{.commands = gpu.list.Get(), .color = color.Get(), .source_generation = 3,
        .visible_width = WIDTH, .visible_height = HEIGHT};
    for (uint32_t sequence = 1; sequence <= 10; ++sequence) {
      ordinary.source_sequence = sequence;
      ordinary.slot = (sequence - 1) % backend::RING_SIZE;
      const bool packed_frame = sequence == 6 || sequence == 7;
      ordinary.native_depth = packed_frame ? packed.Get() : sequence == 9 ? nullptr : native_depth.Get();
      ordinary.native_depth_inverted = sequence != 7 && sequence != 8;
      backend::OutputDx12 delivered;
      backend::MotionSourceDx12 origin;
      backend::AmdFlowReceiptDx12 flow{};
      const auto result = resolved(mixed.get(), &ordinary, backend::AmdFlowRefinement::STANDARD,
                                   &delivered, &origin, &flow, nullptr, DepthPolicy::FIXED_PLANE);
      Check((result == backend::Result::READY || result == backend::Result::WARMING)
                && delivered.source_generation == ordinary.source_generation && delivered.source_sequence == sequence
                && delivered.depth_ready && delivered.depth && delivered.depth != ordinary.native_depth
                && delivered.width == WIDTH && delivered.height == HEIGHT
                && delivered.depth->GetDesc().Format == DXGI_FORMAT_R16_FLOAT,
            "ordinary depth is a distinct normalized image for this frame");
      if (sequence >= 7) {
        Check(result == backend::Result::READY && delivered.motion_ready && delivered.motion
                  && origin == backend::MotionSourceDx12::AMD_ESTIMATED,
              "depth replacement preserves the warmed color flow");
      }
      const auto transfer = gpu.CreateTextureTransfer(delivered.depth);
      gpu.Transition(delivered.depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(delivered.depth, transfer);
      gpu.Transition(delivered.depth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      gpu.Submit();
      const backend::SubmittedDx12 submitted{.fence = gpu.fence.Get(), .value = gpu.serial,
          .source_generation = ordinary.source_generation, .source_sequence = sequence, .slot = ordinary.slot};
      commit_mixed(mixed.get(), &submitted);
      const auto pixels = gpu.ReadTexture(transfer);
      const auto high = packed_frame ? (sequence == 7 ? 0x3b : 0x30) : sequence == 9 ? 0x38 : sequence == 8 ? 0x3a : 0x34;
      Check(pixels.size() == WIDTH * HEIGHT * 2, "ordinary full frame depth coverage");
      for (size_t index = 0; index < pixels.size(); index += 2) {
        Check(pixels[index] == 0 && pixels[index + 1] == high, "expected device Z, inverted Z or fallback plane");
      }
    }
    std::cout << "PASS " << evidence << " ordinary normalized depth and estimated motion through the shared companion\n";

    // No D3D12 device can allocate the requested analysis texture. Native guides must work
    // without it, and only a real request for motion estimation may use the standard grid.
    auto deferred_info = native_info;
    deferred_info.analysis_width = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION + 1u;
    if (resources) {
      std::cout << "Debug allocation interval: discarded=" << resources->GetNumMessagesDiscardedByMessageCountLimit()
                << " limit=" << resources->GetMessageCountLimit() << '\n';
      resources->ClearStoredMessages();
    }
    const auto before_shared = allocations();
    void* deferred_raw = nullptr;
    Check(create(&deferred_info, &deferred_raw) == backend::Result::READY && deferred_raw,
          "native adaptation is independent of optical flow allocation");
    const std::unique_ptr<void, backend::DestroyDx12Fn> deferred(deferred_raw, destroy);
    if (native_allocations != 0) {
      Check(allocations() - before_shared == native_allocations, "cold shared adaptation allocates only native surfaces");
    }
    backend::FrameDx12 supplied{.commands = gpu.list.Get(), .color = color.Get(), .source_generation = 4,
        .motion_to_uv_x = 0.5f, .visible_width = WIDTH, .visible_height = HEIGHT};
    for (uint32_t sequence = 1; sequence <= 11; ++sequence) {
      supplied.source_sequence = sequence;
      supplied.slot = (sequence - 1) % backend::RING_SIZE;
      const bool native = sequence <= 3 || sequence == 11;
      supplied.native_motion = (native || sequence == 4 ? native_motion.Get() : nullptr);
      supplied.motion_includes_jitter = sequence == 4;  // Missing phase makes this field unusable.
      supplied.native_depth = (sequence == 3 ? nullptr : native_depth.Get());
      backend::OutputDx12 delivered;
      backend::MotionSourceDx12 origin;
      backend::AmdFlowReceiptDx12 flow{};
      if (resources) resources->ClearStoredMessages();
      const auto before_record = allocations();
      const auto result = resolved(deferred.get(), &supplied, backend::AmdFlowRefinement::STANDARD,
                                   &delivered, &origin, &flow, nullptr, DepthPolicy::FIXED_PLANE);
      if (native_allocations != 0 && sequence <= 4) {
        Check(sequence == 4 ? allocations() > before_record : allocations() == before_record,
              "allocate the optical flow surfaces only on the first unusable motion input");
      }
      const bool ready = (native ? sequence > 1 : sequence == 10);
      Check(result == (ready ? backend::Result::READY : backend::Result::WARMING)
                && delivered.motion_ready == ready && delivered.depth_ready && delivered.depth
                && delivered.source_generation == supplied.source_generation && delivered.source_sequence == sequence,
            "native and fallback histories follow the current shared source");
      if (native) {
        Check(origin == (ready ? backend::MotionSourceDx12::NATIVE : backend::MotionSourceDx12::UNAVAILABLE)
                  && flow.source_generation == 0 && flow.source_sequence == 0 && flow.grid.width == 0,
              "native motion with either real or plane depth uses no AMD product");
      } else {
        Check(flow.source_generation == supplied.source_generation && flow.source_sequence == sequence
                  && flow.grid == backend::AmdAnalysisExtent(WIDTH, HEIGHT)
                  && flow.fallback == backend::AmdFlowFallback::ANALYSIS_UNAVAILABLE,
              "unusable or missing motion starts the standard grid at the first actual request");
        if (ready) {
          const auto actual = backend::ObserveAmdAnalysis({deferred_info.analysis_width, deferred_info.analysis_height},
              {WIDTH, HEIGHT}, supplied, origin, delivered, flow);
          Check(origin == backend::MotionSourceDx12::AMD_ESTIMATED && actual.grid == flow.grid
                    && actual.refinement.source_sequence == sequence, "deferred analysis reports the actual warmed grid");
          --flow.source_sequence;
          Check(backend::ObserveAmdAnalysis({deferred_info.analysis_width, deferred_info.analysis_height},
                    {WIDTH, HEIGHT}, supplied, origin, delivered, flow).refinement.source_sequence == 0,
                "an earlier grid fallback cannot replace the current receipt");
        }
      }
      const auto transfer = gpu.CreateTextureTransfer(delivered.depth);
      gpu.Transition(delivered.depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(delivered.depth, transfer);
      gpu.Transition(delivered.depth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      gpu.Submit();
      const backend::SubmittedDx12 submitted{.fence = gpu.fence.Get(), .value = gpu.serial,
          .source_generation = supplied.source_generation, .source_sequence = sequence, .slot = supplied.slot};
      commit_mixed(deferred.get(), &submitted);
      const auto pixels = gpu.ReadTexture(transfer);
      Check(pixels.size() == WIDTH * HEIGHT * 2 && pixels[0] == 0 && pixels[1] == (sequence == 3 ? 0x38 : 0x34),
            "depth switches independently between the normalized game surface and the plane");
    }
    if (resources) {
      resources->PopRetrievalFilter();
      resources->PopStorageFilter();
    }
    if (native_allocations) {
      std::cout << "PASS " << evidence << " deferred flow resource creation, native and shared cold count=" << native_allocations << '\n';
    } else {
      std::cout << "SKIP resource creation count: D3D12 debug allocation messages unavailable\n";
    }
    std::cout << "PASS " << evidence << " native guides, deferred flow fallback and native recovery\n";
    if (resolved_hardware) return 0;  // The following queue tests use WARP.
  }
  d3d12_test::Gpu gpu;
  Probe observation{.outputs = {gpu.Texture(8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COPY_DEST),
                              gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST),
                              gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST)}};
  probe = &observation;
  auto module = std::make_shared<backend::client::Module>();
  module->create = +[](const backend::CreateDx12*, void** output) noexcept {
    *output = probe;
    return backend::Result::READY;
  };
  module->destroy = +[](void*) noexcept { ++context_destroys; };
  module->record = +[](void* context, const backend::FrameDx12* frame, backend::OutputDx12* output) noexcept {
    const auto& state = *static_cast<Probe*>(context);
    const std::array inputs{frame->color, frame->native_motion, frame->native_depth};
    for (size_t i = 0; i < inputs.size(); ++i) {
      frame->commands->CopyResource(state.outputs[i].Get(), inputs[i]);
    }
    *output = {.result = backend::Result::READY, .source_generation = frame->source_generation,
               .source_sequence = frame->source_sequence};
    return output->result;
  };
  module->commit = +[](void* context, const backend::SubmittedDx12* point) noexcept {
    auto& state = *static_cast<Probe*>(context);
    state.last_commit = *point;
    if (++state.commits == 1) {
      state.first_commit = *point;
    }
  };
  module->discard_camera = +[](void* context, const backend::FrameDx12*) noexcept { ++static_cast<Probe*>(context)->discards; };
  backend::client::modules.current = std::move(module);

  SignalFaultQueue queue;
  queue.real = gpu.queue.Get();
  GuideSubmission submission;
  backend::client::Delivery delivery;
  struct Gate {
    ComPtr<ID3D12Fence> fence;
    SignalFaultQueue* queue;
    GuideSubmission::ReadPoint* retired_point = nullptr;
    ~Gate() {
      queue->fail_signal = false;
      if (fence != nullptr) fence->Signal(1);
      if (retired_point != nullptr && *retired_point) {
        GuideSubmission::CollectRetired();
        try { Wait(*retired_point); } catch (...) {}
        GuideSubmission::CollectRetired();
      }
    }
  } gate{gpu.fence, &queue};
  const auto color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
  const auto copy_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
  auto color = gpu.Texture(8, 8, color_format, copy_state);
  auto motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, copy_state);
  auto depth = gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT, copy_state);
  const auto later_color = gpu.Texture(8, 8, color_format, copy_state);
  const auto later_motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, copy_state);
  const auto later_depth = gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT, copy_state);
  backend::FrameDx12 frame{.color = color.Get(), .color_state = copy_state, .source_generation = 7,
                           .source_sequence = 1, .native_motion = motion.Get(), .native_depth = depth.Get()};
  GuideSubmission::ReadPoint point;
  const backend::Shader camera{};
  const auto submit = [&](ID3D12CommandQueue* owner) {
    return submission.Submit(owner, frame, {}, &delivery, gate.fence.Get(), 1, nullptr, {}, &camera,
                             nullptr, {}, nullptr, &point);
  };
  Check(!submit(&queue) && point && point.value == 1 && queue.executions == 1 && observation.commits == 0
            && !delivery.HasGuides(7, 1), "failed Signal reports the actual Execute without publishing guides");
  const auto first = point;
  auto* slot = submission.slots[0].get();
  Check(slot != nullptr && slot->inputs[0].Get() == color.Get() && slot->inputs[1].Get() == motion.Get()
            && slot->inputs[2].Get() == depth.Get() && slot->input_fence.Get() == gate.fence.Get(),
        "submission holds exact raw resources and inbound fence");
  color.Reset();
  motion.Reset();
  depth.Reset();
  frame.color = later_color.Get();
  frame.native_motion = later_motion.Get();
  frame.native_depth = later_depth.Get();
  frame.source_sequence = 2;
  Check(!submit(&queue) && !point && queue.executions == 1, "unsealed tail blocks new Execute and clears old receipt");
  point = first;
  Check(!submit(gpu.queue.Get()) && !point && submission.queue.Get() == &queue,
        "another queue cannot retire the outstanding reader");
  submission.WaitForRetirement();
  Check(first.fence->GetCompletedValue() == 0 && slot->inputs[0] != nullptr && observation.discards == 0,
        "retirement skips an unsignaled value and keeps its actual references");

  queue.fail_signal = false;
  submission.RetireCompleted(&delivery);
  Check(observation.commits == 1 && observation.first_commit.fence == first.fence.Get()
            && observation.first_commit.value == first.value && observation.first_commit.source_sequence == 1
            && observation.first_commit.slot == 0 && first.fence->GetCompletedValue() == 0 && slot->input_fence != nullptr,
        "same queue tail attaches the exact backend commit and keeps the slot until completion");
  for (; frame.source_sequence <= backend::RING_SIZE; ++frame.source_sequence) {
    Check(submit(&queue) && point && point.value == frame.source_sequence, "other slots fill behind the real queue wait");
  }
  Check(!submit(&queue) && !point && queue.executions == backend::RING_SIZE,
        "ring never reuses the recovered first slot before its queue point completes");
  Check(SUCCEEDED(gate.fence->Signal(1)), "release real GPU work");
  Wait({.fence = first.fence, .value = backend::RING_SIZE});

  submission.RetireCompleted(&delivery);
  Check(slot->inputs[0] == nullptr && slot->inputs[1] == nullptr && slot->inputs[2] == nullptr
            && slot->input_fence == nullptr && slot->source == nullptr && observation.discards == 0,
        "DIRECT queue completing releases the first slot without a fake discard");
  Check(submit(&queue) && point && point.value == backend::RING_SIZE + 1 && submission.slots[0].get() == slot,
        "ring reuses the exact retired slot");
  Wait(point);

  for (const bool reset_owner : {false, true}) {
    GuideSubmission::ReadPoint detached_point;
    std::weak_ptr<backend::client::Dx12Context> detached_source;
    Gate detached_gate{{}, &queue, &detached_point};
    Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&detached_gate.fence))), "detached input gate");
    const auto commits = observation.commits;
    const uint64_t source_sequence = (reset_owner ? 42 : 41);
    queue.fail_signal = true;
    {
      backend::client::Delivery abandoned_delivery;
      GuideSubmission abandoned;
      auto abandoned_color = gpu.Texture(8, 8, color_format, copy_state);
      auto abandoned_motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, copy_state);
      auto abandoned_depth = gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT, copy_state);
      const backend::FrameDx12 abandoned_frame{.color = abandoned_color.Get(), .color_state = copy_state, .source_generation = 8,
          .source_sequence = source_sequence, .native_motion = abandoned_motion.Get(), .native_depth = abandoned_depth.Get()};
      Check(!abandoned.Submit(&queue, abandoned_frame, {}, &abandoned_delivery, detached_gate.fence.Get(), 1,
                nullptr, {}, &camera, nullptr, {}, nullptr, &detached_point) && detached_point,
            "retirement case starts from an actual Execute with no Signal");
      const auto* active_slot = abandoned.slots[0].get();
      detached_source = active_slot->source;
      if (reset_owner) {
        GuideSubmission moved(std::move(abandoned));
        Check(abandoned.queue == nullptr && abandoned.submitted == 0 && moved.fence.Get() == detached_point.fence.Get()
                  && moved.slots[0].get() == active_slot,
              "move construction transfers the exact in-flight slot and empties the source");
        abandoned = std::move(moved);
        Check(moved.queue == nullptr && moved.submitted == 0 && abandoned.slots[0].get() == active_slot,
              "move assignment restores ownership of the same in-flight slot");
        abandoned = {};
        Check(abandoned.queue == nullptr && abandoned.submitted == 0 && !detached_source.expired(),
              "assigning an empty owner retires the previous in-flight slot");
      }
    }
    GuideSubmission::CollectRetired();
    Check(!detached_source.expired() && detached_point.fence->GetCompletedValue() == 0 && observation.commits == commits,
          "retirement transfers the unfenced producer to a retryable owner");
    queue.fail_signal = false;
    GuideSubmission::CollectRetired();
    Check(!detached_source.expired() && detached_point.fence->GetCompletedValue() == 0
              && observation.commits == commits + 1 && observation.last_commit.fence == detached_point.fence.Get()
              && observation.last_commit.value == detached_point.value && observation.last_commit.source_generation == 8
              && observation.last_commit.source_sequence == source_sequence,
          "retired producer retries its exact queue point and holds resources until real completion");
    Check(SUCCEEDED(detached_gate.fence->Signal(1)), "unblock the retired owner's GPU work");
    Wait(detached_point);
    ++frame.source_sequence;
    Check(submit(&queue) && detached_source.expired(), "a later Submit collects the completed retired owner");
    Wait(point);
  }
  {
    using backend::DepthPolicy;
    auto shared_module = backend::client::modules.current;
    shared_module->record_shared_guides = +[](void* context, const backend::FrameDx12* source,
        backend::AmdFlowRefinement, backend::OutputDx12* output, backend::MotionSourceDx12* origin,
        backend::AmdFlowReceiptDx12*, backend::StandaloneDepthPrefixDx12*, DepthPolicy policy) noexcept {
      auto& state = *static_cast<Probe*>(context);
      ++state.shared_records;
      *origin = backend::MotionSourceDx12::AMD_ESTIMATED;
      *output = {.result = backend::Result::READY, .motion = state.outputs[1].Get(), .depth = state.outputs[2].Get(),
          .source_generation = source->source_generation, .source_sequence = source->source_sequence, .motion_ready = true,
          .depth_ready = source->native_depth != nullptr || (source->want_estimated_depth && policy == DepthPolicy::FIXED_PLANE)};
      return output->result;
    };
    GuideSubmission shared_submission;
    backend::client::Delivery shared_delivery;
    backend::FrameDx12 source{.color = later_color.Get(), .color_state = copy_state,
        .source_generation = 10, .source_sequence = 1};
    const auto submit_shared = [&](DepthPolicy policy, uint64_t write = 1) {
      return shared_submission.Submit(&queue, source, {}, &shared_delivery, gate.fence.Get(), write,
                                      nullptr, {}, nullptr, nullptr, {}, nullptr, nullptr, false, false, policy);
    };
    Check(submit_shared(DepthPolicy::FIXED_PLANE) && shared_delivery.guides.depth_ready
            && shared_delivery.depth_policy == DepthPolicy::FIXED_PLANE
            && shared_delivery.depth_binding == backend::client::DepthBindingDx12::FIXED_PLANE, "fixed depth publishes without inference");
    Wait({.fence = shared_delivery.fence, .value = shared_delivery.value});
    Check(submit_shared(DepthPolicy::EVERY_FRAME) && shared_delivery.depth_policy == DepthPolicy::FIXED_PLANE
            && observation.shared_records == 1, "a second reader keeps the source's selected policy");
    Check(SUCCEEDED(gate.fence->Signal(2)), "mark the rewritten source");
    Check(submit_shared(DepthPolicy::EVERY_FRAME, 2) && shared_delivery.guides.depth_ready
            && shared_delivery.depth_policy == DepthPolicy::FIXED_PLANE
            && observation.shared_records == 2,
          "a rewritten source gets exactly one fixed-plane submission");
    Wait({.fence = shared_delivery.fence, .value = shared_delivery.value});
    ++source.source_sequence;
    source.native_depth = later_depth.Get();
    Check(submit_shared(DepthPolicy::EVERY_FRAME, 2) && shared_delivery.native_depth && shared_delivery.guides.depth_ready
            && observation.shared_records == 3 && shared_delivery.depth_binding == backend::client::DepthBindingDx12::NATIVE, "native depth takes priority");
    Wait({.fence = shared_delivery.fence, .value = shared_delivery.value});

    ++source.source_sequence;
    source.native_depth = nullptr;
    queue.fail_signal = true;
    Check(!submit_shared(DepthPolicy::EVERY_FRAME, 2) && observation.shared_records == 4,
          "an executed source with a missing Signal publishes no guides");
    queue.fail_signal = false;
    auto moved_submission = std::move(shared_submission);
    shared_submission = std::move(moved_submission);
    Check(!submit_shared(DepthPolicy::EVERY_FRAME, 2) && observation.shared_records == 4, "the same source never retries guide execution");
    std::cout << "PASS shared depth selection, native priority and one submission per source version\n";
  }
  ComPtr<ID3D12InfoQueue> info;
  if (debug != nullptr && SUCCEEDED(gpu.device.As(&info))) {
    D3D12_MESSAGE_SEVERITY severities[]{D3D12_MESSAGE_SEVERITY_CORRUPTION, D3D12_MESSAGE_SEVERITY_ERROR};
    D3D12_INFO_QUEUE_FILTER filter{.AllowList = {.NumSeverities = 2, .pSeverityList = severities}};
    Check(SUCCEEDED(info->AddRetrievalFilterEntries(&filter)) && info->GetNumStoredMessagesAllowedByRetrievalFilter() == 0,
          "D3D12 debug layer reports no resource lifetime errors");
  }
  submission = {};
  delivery = {};
  const auto destroys = context_destroys;
  auto normal_context = std::make_shared<backend::client::Dx12Context>(gpu.device.Get(), 8, 8, color_format, camera);
  Check(normal_context->native == &observation, "normal release uses the mock native context");
  normal_context.reset();
  Check(context_destroys == destroys + 1, "normal release destroys the mock native context exactly once");

  auto terminating_context = std::make_shared<backend::client::Dx12Context>(gpu.device.Get(), 8, 8, color_format, camera);
  Check(terminating_context->native == &observation, "termination release uses the mock native context");
  const std::weak_ptr<backend::client::Dx12Context> terminating_context_lifetime = terminating_context;
  // Run last because marking process termination is irreversible.
  backend::client::BeginProcessTermination();
  terminating_context.reset();
  Check(terminating_context_lifetime.expired() && context_destroys == destroys + 1,
        "last context release during process termination skips the mock destroy callback");

  std::cout << "PASS WARP+MOCK GuideSubmission Signal failure, ring reuse, "
               "retirement after destruction or move reset, "
               "and context release during process termination\n";
  return 0;
} catch (const std::exception& failure) {
  std::cerr << failure.what() << '\n';
  return 1;
}
