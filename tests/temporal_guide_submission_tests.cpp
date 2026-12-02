/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3dcompiler.h>
#include <d3d12sdklayers.h>

#include <array>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>

#include <temporal_client.hpp>

#include "d3d12_test_gpu.hpp"

namespace {
namespace backend = renodx::addons::dlss5::temporal_backend;
using backend::client::GuideSubmission;
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;

struct SignalFaultQueue final : ID3D12CommandQueue {
  ID3D12CommandQueue* real = nullptr;
  bool fail_signal = true;
  uint32_t executions = 0;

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
    return (fail_signal ? E_FAIL : real->Signal(fence, value));
  }
  HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* fence, UINT64 value) override { return real->Wait(fence, value); }
  HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64*, UINT64*) override { return E_NOTIMPL; }
  D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return real->GetDesc(); }
};

struct Probe {
  std::array<ComPtr<ID3D12Resource>, 3> outputs;
  backend::SubmittedDx12 first_commit, last_commit;
  unsigned commits = 0, discards = 0;
  unsigned shared_records = 0, inference_submissions = 0;
  bool depth_prepared = false;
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
}  // namespace

int main() try {
#if defined(NR_NEXUS_DEV_CONTROL)
  std::cout << "Guide submission fixture mode: DEV\n";
#else
  std::cout << "Guide submission fixture mode: ordinary\n";
#endif
  ComPtr<ID3D12Debug> debug;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
    debug->EnableDebugLayer();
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
  ComPtr<ID3D12CommandQueue> compute;
  SignalFaultQueue depth_queue;
  ComPtr<ID3D12CommandAllocator> depth_allocator;
  ComPtr<ID3D12GraphicsCommandList> depth_commands;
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
  } gate{gpu.fence, &queue}, depth_gate{{}, &depth_queue};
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

  constexpr auto compute_type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
  const D3D12_COMMAND_QUEUE_DESC depth_desc{.Type = compute_type};
  Check(SUCCEEDED(gpu.device->CreateCommandQueue(&depth_desc, IID_PPV_ARGS(&compute))), "WARP depth queue");
  depth_queue.real = compute.Get();
  Check(SUCCEEDED(gpu.device->CreateCommandAllocator(compute_type, IID_PPV_ARGS(&depth_allocator))),
        "depth read allocator");
  Check(SUCCEEDED(gpu.device->CreateCommandList(0, compute_type, depth_allocator.Get(), nullptr,
                                               IID_PPV_ARGS(&depth_commands))),
        "depth read commands");
  depth_commands->CopyResource(observation.outputs[0].Get(), slot->inputs[0].Get());
  Check(SUCCEEDED(depth_commands->Close()), "close depth read");
  ComPtr<ID3D12Fence> packed_input;
  GuideSubmission::ReadPoint depth_read{.value = first.value};
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&packed_input)))
            && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&depth_gate.fence)))
            && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&depth_read.fence))),
        "depth input, gate and completion fences");
  Check(SUCCEEDED(queue.Signal(packed_input.Get(), depth_read.value))
            && SUCCEEDED(depth_queue.Wait(packed_input.Get(), depth_read.value))
            && SUCCEEDED(depth_queue.Wait(depth_gate.fence.Get(), 1)),
        "compute queue waits for the packed input and test gate");
  slot->depth_input_fence = packed_input;
  slot->in_flight_depth_queue = &depth_queue;
  slot->depth_done = depth_read;
  slot->depth_unfenced = true;
  auto* packed_input_identity = packed_input.Get();
  packed_input.Reset();
  ID3D12CommandList* depth_lists[]{depth_commands.Get()};
  depth_queue.ExecuteCommandLists(1, depth_lists);

  Check(!slot->SealDepth() && !slot->DepthRetired(), "failed depth Signal leaves the compute read unfenced");
  submission.RetireCompleted(&delivery);
  Check(!submit(&queue) && !point && queue.executions == backend::RING_SIZE && slot->depth_unfenced
            && slot->depth_input_fence.Get() == packed_input_identity && slot->inputs[0] != nullptr,
        "completed DIRECT work cannot retire or reuse a slot with an unfenced compute read");

  depth_queue.fail_signal = false;
  submission.RetireCompleted(&delivery);
  Check(!submit(&queue) && !point && queue.executions == backend::RING_SIZE && !slot->depth_unfenced
            && !slot->DepthRetired() && slot->depth_input_fence.Get() == packed_input_identity
            && slot->inputs[0] != nullptr,
        "a successful depth Signal still holds the slot and packed input until compute completion");

  Check(SUCCEEDED(depth_gate.fence->Signal(1)), "release the compute read");
  Wait(depth_read);
  Check(slot->DepthRetired(), "compute completion retires the depth read");
  submission.RetireCompleted(&delivery);
  Check(slot->inputs[0] == nullptr && slot->inputs[1] == nullptr && slot->inputs[2] == nullptr
            && slot->input_fence == nullptr && slot->source == nullptr && observation.discards == 0
            && !slot->depth_done && slot->depth_input_fence == nullptr && slot->in_flight_depth_queue == nullptr,
        "both queues completing releases the first slot and its depth input without a fake discard");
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
    using backend::DepthCoverage;
    Check(backend::CanReadOrderedDepth(DepthCoverage::PENDING)
            && backend::CanReadOrderedDepth(DepthCoverage::FULL)
            && !backend::CanReadOrderedDepth(DepthCoverage::INCOMPLETE)
            && !backend::CanReadOrderedDepth(DepthCoverage::UNAVAILABLE),
          "a valid GPU dependency allows a depth read while coverage is pending");
    auto shared_module = backend::client::modules.current;
    shared_module->record_shared_guides = +[](void* context, const backend::FrameDx12* source,
        backend::AmdFlowRefinement, backend::OutputDx12* output, backend::MotionSourceDx12* origin,
        backend::AmdFlowReceiptDx12*, backend::StandaloneDepthPrefixDx12* prefix, DepthPolicy policy) noexcept {
      auto& state = *static_cast<Probe*>(context);
      ++state.shared_records;
      state.depth_prepared = prefix != nullptr && prefix->owner != nullptr
          && policy == DepthPolicy::EVERY_FRAME && source->want_estimated_depth && source->native_depth == nullptr;
      *origin = backend::MotionSourceDx12::AMD_ESTIMATED;
      *output = {.result = backend::Result::READY, .motion = state.outputs[1].Get(), .depth = state.outputs[2].Get(),
          .source_generation = source->source_generation, .source_sequence = source->source_sequence, .motion_ready = true,
          .depth_ready = source->native_depth != nullptr || (source->want_estimated_depth && policy == DepthPolicy::FIXED_PLANE)};
      return output->result;
    };
    shared_module->enable_standalone_estimate = +[](void*, ID3D12CommandQueue*) noexcept {};
    shared_module->enqueue_standalone_estimate = +[](void* context, const backend::FrameDx12*,
        backend::StandaloneEstimatedGuidesDx12* output) noexcept {
      auto& state = *static_cast<Probe*>(context);
      if (!state.depth_prepared) return false;
      ++state.inference_submissions;
      state.depth_prepared = false;
      *output = {.depth = state.outputs[2].Get()};
      return true;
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
            && observation.inference_submissions == 0, "fixed depth publishes without inference");
    Wait({.fence = shared_delivery.fence, .value = shared_delivery.value});
    Check(submit_shared(DepthPolicy::EVERY_FRAME) && shared_delivery.depth_policy == DepthPolicy::FIXED_PLANE
            && observation.shared_records == 1, "a second reader keeps the source's selected policy");
    Check(SUCCEEDED(gate.fence->Signal(2)), "mark the rewritten source");
    Check(submit_shared(DepthPolicy::EVERY_FRAME, 2) && shared_delivery.guides.depth_ready
            && shared_delivery.depth_policy == DepthPolicy::EVERY_FRAME
            && observation.shared_records == 2 && observation.inference_submissions == 1,
          "a rewritten source gets exactly one current-depth submission");
    Wait({.fence = shared_delivery.fence, .value = shared_delivery.value});
    ++source.source_sequence;
    source.native_depth = later_depth.Get();
    Check(submit_shared(DepthPolicy::EVERY_FRAME, 2) && shared_delivery.native_depth && shared_delivery.guides.depth_ready
            && observation.shared_records == 3 && observation.inference_submissions == 1, "native depth skips inference");
    Wait({.fence = shared_delivery.fence, .value = shared_delivery.value});

    ++source.source_sequence;
    source.native_depth = nullptr;
    queue.fail_signal = true;
    Check(!submit_shared(DepthPolicy::EVERY_FRAME, 2) && observation.inference_submissions == 2,
          "an executed source with a missing Signal publishes no guides");
    queue.fail_signal = false;
    auto moved_submission = std::move(shared_submission);
    shared_submission = std::move(moved_submission);
    Check(!submit_shared(DepthPolicy::EVERY_FRAME, 2) && observation.shared_records == 4
            && observation.inference_submissions == 2, "the same source never retries model execution");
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

  std::cout << "PASS WARP+MOCK GuideSubmission Signal failure, split depth retirement, ring reuse, "
               "retirement after destruction or move reset, "
               "and context release during process termination\n";
  return 0;
} catch (const std::exception& failure) {
  std::cerr << failure.what() << '\n';
  return 1;
}
