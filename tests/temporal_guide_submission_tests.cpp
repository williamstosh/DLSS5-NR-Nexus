/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3dcompiler.h>
#include <d3d12sdklayers.h>

#include <array>
#include <cstdint>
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
  ID3D12Fence* allowed_signal = nullptr;
  GuideSubmission::ReadPoint last_signal;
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
    if (fail_signal && fence != allowed_signal) return E_FAIL;
    const auto result = real->Signal(fence, value);
    if (SUCCEEDED(result)) {
      last_signal.fence = fence;
      last_signal.value = value;
    }
    return result;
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
  backend::SubmittedDx12 depth_commit;
  GuideSubmission::ReadPoint depth_commit_input;
  unsigned depth_commits = 0;
  ID3D12CommandQueue* estimate_queue = nullptr;
  ID3D12GraphicsCommandList* estimate_commands = nullptr;
  bool estimate_produced = false;
  unsigned estimate_attempts = 0;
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
  backend::client::modules.current = module;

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
  module->record_amd_flow = +[](void* context, const backend::FrameDx12* frame, const backend::MediaTicketDx12*,
      backend::AmdFlowRefinement, backend::OutputDx12* output,
      backend::MotionSourceDx12*, backend::AmdFlowReceiptDx12*) noexcept {
    return backend::client::modules.current->record(context, frame, output);
  };
  module->record_amd_flow_with_depth_prefix = +[](void* context, const backend::FrameDx12* frame,
      backend::AmdFlowRefinement, backend::OutputDx12* output, backend::MotionSourceDx12* motion_source,
      backend::AmdFlowReceiptDx12*, backend::StandaloneDepthPrefixDx12* prefix) noexcept {
    auto& state = *static_cast<Probe*>(context);
    state.estimate_queue = prefix->compute;
    prefix->recorded = true;
    prefix->packed = true;
    *motion_source = backend::MotionSourceDx12::AMD_ESTIMATED;
    *output = {.result = backend::Result::READY, .source_generation = frame->source_generation,
               .source_sequence = frame->source_sequence, .motion_ready = true};
    return output->result;
  };
  module->enable_standalone_estimate = +[](void*, ID3D12CommandQueue*) noexcept {};
  module->enqueue_standalone_estimate = +[](void* context, const backend::FrameDx12* frame,
      backend::StandaloneEstimatedGuidesDx12* estimated) noexcept {
    auto& state = *static_cast<Probe*>(context);
    ++state.estimate_attempts;
    ID3D12CommandList* lists[]{state.estimate_commands};
    state.estimate_queue->ExecuteCommandLists(1, lists);
    if (!state.estimate_produced) return false;
    *estimated = {.motion = state.outputs[1].Get(), .depth = state.outputs[2].Get(),
                  .reference_sequence = frame->source_sequence - 1};
    return true;
  };
  module->commit_with_current_depth = +[](void* context, const backend::SubmittedDx12* point,
      ID3D12Fence* depth_fence, uint64_t depth_value) noexcept {
    auto& state = *static_cast<Probe*>(context);
    ++state.depth_commits;
    state.depth_commit = *point;
    state.depth_commit_input.fence = depth_fence;
    state.depth_commit_input.value = depth_value;
  };

  GuideSubmission split_submission;
  backend::client::Delivery split_delivery;
  split_submission.depth_queue = &depth_queue;
  split_submission.tried_depth_queue = true;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&split_submission.packed_depth_fence))),
        "packed input fence for the actual split submissions");
  enum class SplitCase { READY, RETRY_GUIDE_SIGNAL, NO_ESTIMATE, FAILED_DEPTH_SIGNAL, LEGACY };
  for (const auto scenario : {SplitCase::READY, SplitCase::RETRY_GUIDE_SIGNAL, SplitCase::NO_ESTIMATE,
                              SplitCase::FAILED_DEPTH_SIGNAL, SplitCase::LEGACY}) {
    Gate reset_guide_signal{{}, &queue};
    Gate split_depth_gate{{}, &depth_queue};
    Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&split_depth_gate.fence))),
          "gate the actual compute queue completion");
    Check(SUCCEEDED(depth_allocator->Reset()) && SUCCEEDED(depth_commands->Reset(depth_allocator.Get(), nullptr)),
          "record fresh mock compute work");
    depth_commands->CopyResource(observation.outputs[0].Get(), frame.color);
    Check(SUCCEEDED(depth_commands->Close()) && SUCCEEDED(depth_queue.Wait(split_depth_gate.fence.Get(), 1)),
          "queue the compute gate before submitting the estimate");

    const bool retry_guide_signal = scenario == SplitCase::RETRY_GUIDE_SIGNAL;
    const bool fail_depth_signal = scenario == SplitCase::FAILED_DEPTH_SIGNAL;
    const bool expect_depth_commit = scenario == SplitCase::READY || retry_guide_signal;
    if (scenario == SplitCase::LEGACY) {
      module->commit_with_current_depth = nullptr;
    }
    observation.estimate_commands = depth_commands.Get();
    observation.estimate_produced = scenario != SplitCase::NO_ESTIMATE;
    const auto estimate_attempts = observation.estimate_attempts;
    const auto commits = observation.commits;
    const auto depth_commits = observation.depth_commits;
    ++frame.source_sequence;
    const auto slot_index = split_submission.submitted % split_submission.slots.size();

    // Fail the guide tail, while still letting DIRECT signal the packed compute input.
    queue.allowed_signal = split_submission.packed_depth_fence.Get();
    queue.fail_signal = retry_guide_signal;
    depth_queue.last_signal = {};
    depth_queue.fail_signal = fail_depth_signal;
    GuideSubmission::ReadPoint split_point;
    const bool submitted = split_submission.Submit(&queue, frame, {}, &split_delivery, gate.fence.Get(), 1,
        nullptr, {}, nullptr, nullptr, {}, nullptr, &split_point, true, true);
    Check(submitted == !retry_guide_signal && split_point && observation.estimate_attempts == estimate_attempts + 1,
          "each case executes a real split submission and calls the current estimate once");
    const auto current_depth_signal = depth_queue.last_signal;
    Check(static_cast<bool>(current_depth_signal) == !fail_depth_signal,
          "the mock failure control distinguishes a queued compute Signal from an unfenced estimate");
    if (retry_guide_signal) {
      Check(observation.commits == commits && observation.depth_commits == depth_commits,
            "failed guide Signal defers both commit callbacks despite the queued compute Signal");
      queue.fail_signal = false;
      split_submission.RetireCompleted(&split_delivery);
    }
    queue.allowed_signal = nullptr;

    const unsigned expected_commits = commits + (expect_depth_commit ? 0u : 1u);
    const unsigned expected_depth_commits = depth_commits + (expect_depth_commit ? 1u : 0u);
    Check(observation.commits == expected_commits && observation.depth_commits == expected_depth_commits,
          "commit uses the depth callback only for a successful fenced estimate and a supporting companion");
    const auto& committed = (expect_depth_commit ? observation.depth_commit : observation.last_commit);
    Check(committed.fence == split_point.fence.Get() && committed.value == split_point.value
              && committed.source_generation == frame.source_generation && committed.source_sequence == frame.source_sequence
              && committed.slot == slot_index,
          "both callbacks carry the exact guide submission receipt");
    if (expect_depth_commit) {
      Check(observation.depth_commit_input.fence.Get() == current_depth_signal.fence.Get()
                && observation.depth_commit_input.value == current_depth_signal.value
                && current_depth_signal.fence.Get() != split_point.fence.Get()
                && current_depth_signal.fence->GetCompletedValue() == 0,
            "commit receives the actual pending compute Signal point, including after guide retry");
    }

    Wait(split_point);
    depth_queue.fail_signal = false;
    split_submission.RetireCompleted(&split_delivery);
    Check(static_cast<bool>(depth_queue.last_signal), "compute work has a completion point for retirement");
    Check(SUCCEEDED(split_depth_gate.fence->Signal(1)), "release the mock current estimate");
    Wait(depth_queue.last_signal);
    split_submission.RetireCompleted(&split_delivery);
    Check(observation.commits == expected_commits && observation.depth_commits == expected_depth_commits
              && observation.estimate_attempts == estimate_attempts + 1,
          "queue completion neither repeats commit nor reruns the current estimate");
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

  std::cout << "PASS WARP+MOCK GuideSubmission Signal failure, split depth retirement and commit, ring reuse, "
               "retirement after destruction or move reset, "
               "and context release during process termination\n";
  return 0;
} catch (const std::exception& failure) {
  std::cerr << failure.what() << '\n';
  return 1;
}
