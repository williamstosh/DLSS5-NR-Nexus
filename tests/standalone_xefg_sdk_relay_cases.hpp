/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

#include "standalone_xefg_handoff_cases.hpp"

namespace standalone_xefg_sdk_relay_cases {
namespace handoff = standalone_xefg_handoff_cases;
namespace sdk = handoff::sdk;
namespace staged = handoff::backend::standalone_xefg_output;
using handoff::ComPtr;
using handoff::Output;

struct Fixture : handoff::Fixture {
  static constexpr UINT PHYSICAL_LATENCY = 2;

  struct PhysicalCall {
    UINT interval;
    UINT flags;
    Output output;
    bool present1;
    bool operator==(const PhysicalCall&) const = default;
  };

  HRESULT Receive(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, bool present1) {
    Output output = Output::BASE;
    if (parameters != nullptr && parameters->DirtyRectsCount == 1 && parameters->pDirtyRects != nullptr) {
      output = static_cast<Output>(parameters->pDirtyRects[0].left);
    }
    {
      std::lock_guard lock(calls_mutex);
      if (call_count >= calls.size()) return E_UNEXPECTED;
      calls[call_count++] = {interval, flags, output, present1};
      if ((flags & DXGI_PRESENT_TEST) != 0) return DXGI_STATUS_OCCLUDED;
      if (output == Output::NEW_SDK_BASE && next_base_busy) {
        next_base_busy = false;
        return DXGI_ERROR_WAS_STILL_DRAWING;
      }
    }
    return RecordPhysical(interval, flags, output);
  }

  std::size_t CallCount() {
    std::lock_guard lock(calls_mutex);
    return call_count;
  }

  std::mutex calls_mutex;
  std::array<PhysicalCall, 5> calls{};
  std::size_t call_count = 0;
  bool next_base_busy = true;
  UINT physical_latency = PHYSICAL_LATENCY;
  UINT physical_latency_sets = 0;
  UINT physical_latency_gets = 0;
  UINT physical_latency_waitables = 0;
  ComPtr<ID3D12CommandQueue> sdk_application_queue;
};

template <typename Check>
void RunRetainedQueueTopology(const Check& check) {
  Fixture fixture;
  handoff::Fixture::active = &fixture;
  fixture.simulate_interpolation = true;
  fixture.old_callbacks = handoff::OldCallbacks::CONFIGURED_GROUP;
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr D3D12_COMMAND_QUEUE_DESC direct{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> creation_queue;
  ComPtr<ID3D12Fence> future_output;
  const bool ready = SUCCEEDED(fixture.InitializeFixture(description))
      && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&direct, IID_PPV_ARGS(&creation_queue)))
      && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&direct, IID_PPV_ARGS(&fixture.generation_queue)))
      && SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&future_output)));
  const auto* game_identity = sdk::CanonicalDeviceIdentity(fixture.application_queue.Get());
  const auto* producer_identity = sdk::CanonicalDeviceIdentity(fixture.generation_queue.Get());
  const auto* physical_identity = sdk::CanonicalDeviceIdentity(creation_queue.Get());
  const bool independent = ready && game_identity != nullptr && producer_identity != nullptr && physical_identity != nullptr
      && game_identity != producer_identity && game_identity != physical_identity && producer_identity != physical_identity;
  check(independent, "retained relay has independent WARP game, Intel producer and physical creation queues");
  if (!independent) return;

  fixture.proxy.Set(20, +[](handoff::cases::Mock::Com* object, HWND* window) -> HRESULT {
    *window = reinterpret_cast<HWND>(&handoff::Fixture::Get(object));
    return S_OK;
  });
  const auto window = reinterpret_cast<HWND>(static_cast<handoff::Fixture*>(&fixture));
  const auto physical = std::make_shared<staged::PhysicalOutput>(true);
  ComPtr<staged::Factory> original;
  original.Attach(new staged::Factory(window, fixture.factory.Get(), nullptr, fixture.graphics_device.Get(),
      &handoff::Fixture::CreatePhysical, nullptr, {}, nullptr, false, physical, true));
  {
    ComPtr<IDXGISwapChain1> chain;
    const auto created = original->CreateSwapChainForHwnd(creation_queue.Get(), window, &description, nullptr, nullptr, &chain);
    const bool retained = created == S_OK && chain.Get() == fixture.proxy.As<IDXGISwapChain1>()
        && physical->DisplayQueue() == creation_queue.Get() && fixture.creations == 1;
    check(retained, "the retained swap chain records its original physical creation queue");
    if (!retained) return;
  }
  original.Reset();

  fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
  fixture.runtime->compatibility_capacity = 3;
  fixture.runtime->xefgSwapChainD3D12InitFromSwapChainDesc =
      +[](xefg_swapchain_handle_t, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
          const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, ID3D12CommandQueue* application,
          IDXGIFactory2* factory, const xefg_swapchain_d3d12_init_params_t* init) {
        auto& mock = static_cast<Fixture&>(*handoff::Fixture::active);
        mock.sdk_application_queue = application;
        mock.initialization = *init;
        ComPtr<IDXGISwapChain1> chain;
        const auto created = factory->CreateSwapChainForHwnd(mock.generation_queue.Get(), hwnd, desc, fullscreen, nullptr, &chain);
        return (SUCCEEDED(created) && SUCCEEDED(chain.As(&mock.sdk_chain))
                    ? XEFG_SWAPCHAIN_RESULT_SUCCESS : XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE);
      };
  sdk::Window replacement;
  // The fake SDK supplies the receiver calls. No Intel image or Detour is loaded.
  fixture.runtime->direct_attached = true;
  const auto initialized = handoff::adapter::InitializeWindow(&replacement,
      {.runtime = fixture.runtime, .queue = fixture.generation_queue.Get(), .factory = fixture.factory.Get(),
       .window = window, .description = description, .settings = {.interpolations = 3},
       .create_paced_output = &handoff::Fixture::CreatePhysical, .retained_output = physical,
       .managed_handoff = true, .application_queue = fixture.application_queue.Get()},
      nullptr, nullptr, fixture.application_queue.Get());
  fixture.runtime->direct_attached = false;
  const bool same_output = initialized >= 0 && replacement.UsesNativeOutput() && fixture.sdk_chain != nullptr
      && fixture.sdk_chain.Get() != physical->Chain() && physical->Chain() == fixture.proxy.As<IDXGISwapChain4>()
      && fixture.display_queue.Get() == creation_queue.Get() && physical->DisplayQueue() == creation_queue.Get()
      && fixture.creations == 1;
  check(same_output && fixture.sdk_application_queue.Get() == fixture.application_queue.Get(),
        "retained SDK initialization receives the distinct game queue and keeps the original physical chain and queue");
  if (!same_output || fixture.sdk_application_queue == nullptr) return;
  const bool writer = replacement.TakeOutputFrom(nullptr, 0);
  check(writer, "the replacement SDK Window takes the retained writer");
  if (!writer) return;

  ComPtr<ID3D12Resource> source;
  auto* const relay = fixture.sdk_chain.Get();
  const auto buffer = relay->GetBuffer(relay->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&source));
  const bool paint_ready = SUCCEEDED(buffer) && SUCCEEDED(fixture.sdk_base_copy.Begin(fixture.graphics_device.Get()));
  check(paint_ready, "the producer has a virtual slot for a distinct test pixel");
  if (!paint_ready) return;
  constexpr UINT marker = 173;
  fixture.sdk_base_copy.Paint(fixture.graphics_device.Get(), source.Get(),
                             fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), marker);

  // With a shared application/display queue, the relay's producer wait would
  // prevent the future signal. Unblock both fences on every failure path.
  const auto release_gates = [&](ID3D12Fence* producer_gate) {
    future_output->Signal(1);
    producer_gate->Signal(1);
  };
  std::unique_ptr<ID3D12Fence, decltype(release_gates)> gate(fixture.block_old.Get(), release_gates);
  const bool submitted = SUCCEEDED(fixture.sdk_base_copy.Submit(fixture.generation_queue.Get()))
      && SUCCEEDED(fixture.sdk_application_queue->Wait(future_output.Get(), 1))
      && SUCCEEDED(fixture.sdk_application_queue->Signal(fixture.application_progress.Get(), 1))
      && fixture.AdmitTagged(Output::NEW_INTERPOLATION, 0, DXGI_PRESENT_DO_NOT_WAIT, relay) == S_OK
      && SUCCEEDED(fixture.generation_queue->Wait(gate.get(), 1))
      && SUCCEEDED(fixture.generation_queue->Signal(future_output.Get(), 1))
      && SUCCEEDED(creation_queue->Signal(fixture.display_progress.Get(), 1));
  check(submitted, "one relay Present reaches the original physical receiver while a future producer signal is held");
  if (!submitted) return;

  const bool copy_finished = handoff::Await([&] { return fixture.display_progress->GetCompletedValue() == 1; });
  bool copied_pixel = false;
  if (copy_finished) {
    const D3D12_RANGE range{0, 1};
    void* mapped = nullptr;
    if (SUCCEEDED(fixture.readback_markers->Map(0, &range, &mapped))) {
      copied_pixel = *static_cast<const uint8_t*>(mapped) == marker;
      const D3D12_RANGE unwritten{0, 0};
      fixture.readback_markers->Unmap(0, &unwritten);
    }
  }
  check(copy_finished && copied_pixel && fixture.presented == 1 && future_output->GetCompletedValue() == 0
            && fixture.application_progress->GetCompletedValue() == 0,
        "the original display queue copies the pixel before the SDK game queue's future-output wait resolves");
  if (!copy_finished) return;
  const bool drained = SUCCEEDED(gate->Signal(1)) && handoff::Await([&] {
    return future_output->GetCompletedValue() == 1 && fixture.application_progress->GetCompletedValue() == 1;
  });
  check(drained, "releasing the gate lets the Intel producer and SDK game queue retire in order");
  if (drained) {
    static_cast<void>(gate.release());
  }
}

template <typename Check>
void Run(const Check& check) {
  RunRetainedQueueTopology(check);
  Fixture fixture;
  handoff::Fixture::active = &fixture;
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr D3D12_COMMAND_QUEUE_DESC direct_queue{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  const bool ready = SUCCEEDED(fixture.InitializeFixture(description))
      && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&direct_queue, IID_PPV_ARGS(&fixture.generation_queue)));
  check(ready, "SDK relay fixture has two distinct queues on one WARP device");
  if (!ready) return;

  fixture.proxy.Set(20, +[](handoff::cases::Mock::Com* object, HWND* window) -> HRESULT {
    *window = reinterpret_cast<HWND>(&handoff::Fixture::Get(object));
    return S_OK;
  });
  fixture.proxy.Set(8, +[](handoff::cases::Mock::Com* object, UINT interval, UINT flags) -> HRESULT {
    return static_cast<Fixture&>(handoff::Fixture::Get(object)).Receive(interval, flags, nullptr, false);
  });
  fixture.proxy.Set(22, +[](handoff::cases::Mock::Com* object, UINT interval, UINT flags,
                            const DXGI_PRESENT_PARAMETERS* parameters) -> HRESULT {
    return static_cast<Fixture&>(handoff::Fixture::Get(object)).Receive(interval, flags, parameters, true);
  });
  fixture.proxy.Set(31, +[](handoff::cases::Mock::Com* object, UINT latency) -> HRESULT {
    auto& mock = static_cast<Fixture&>(handoff::Fixture::Get(object));
    ++mock.physical_latency_sets;
    mock.physical_latency = latency;
    return S_OK;
  });
  fixture.proxy.Set(32, +[](handoff::cases::Mock::Com* object, UINT* latency) -> HRESULT {
    auto& mock = static_cast<Fixture&>(handoff::Fixture::Get(object));
    ++mock.physical_latency_gets;
    *latency = mock.physical_latency;
    return S_OK;
  });
  fixture.proxy.Set(33, +[](handoff::cases::Mock::Com* object) -> HANDLE {
    ++static_cast<Fixture&>(handoff::Fixture::Get(object)).physical_latency_waitables;
    return nullptr;
  });

  const auto window = reinterpret_cast<HWND>(static_cast<handoff::Fixture*>(&fixture));
  const auto physical = std::make_shared<staged::PhysicalOutput>(true);
  const auto factory = [&](const std::shared_ptr<staged::Timing>& relay = {}, bool allow_relay = false) {
    ComPtr<staged::Factory> result;
    result.Attach(new staged::Factory(window, fixture.factory.Get(), nullptr, fixture.graphics_device.Get(),
        &handoff::Fixture::CreatePhysical, relay ? &staged::SwapChain::Wrap : nullptr,
        relay, nullptr, false, physical, true, allow_relay));
    return result;
  };
  const auto open = [&](IDXGIFactory2* owner, ID3D12CommandQueue* producer, IDXGISwapChain1** chain) {
    return owner->CreateSwapChainForHwnd(producer, window, &description, nullptr, nullptr, chain);
  };
  auto original = factory();
  ComPtr<IDXGISwapChain1> chain;
  const bool created = open(original.Get(), fixture.application_queue.Get(), &chain) == S_OK
      && chain.Get() == fixture.proxy.As<IDXGISwapChain1>() && fixture.creations == 1
      && physical->DisplayQueue() == fixture.application_queue.Get();
  check(created, "the original SDK factory creates exactly one physical chain on its original queue");
  if (!created) return;
  chain.Reset();
  original.Reset();

  auto unwrapped = factory();
  check(open(unwrapped.Get(), fixture.generation_queue.Get(), &chain) == DXGI_ERROR_UNSUPPORTED
            && chain == nullptr && fixture.creations == 1,
        "a different producer cannot borrow the physical chain without relay opt-in");
  unwrapped.Reset();

  const int previous_writer = 0;
  const int sdk_writer = 0;
  const bool has_writer = physical->ChangeWriter(nullptr, &previous_writer);
  check(has_writer, "the original physical writer is held while the relay is created");
  if (!has_writer) return;
  const auto timing = std::make_shared<staged::Timing>(
      fixture.generation_queue.Get(), physical, false, 1, nullptr, false, &sdk_writer);
  auto replacement = factory(timing, true);
  ComPtr<IDXGISwapChain4> relay;
  const bool relayed = open(replacement.Get(), fixture.generation_queue.Get(), &chain) == S_OK
      && SUCCEEDED(chain.As(&relay)) && relay.Get() != physical->Chain()
      && physical->Chain() == fixture.proxy.As<IDXGISwapChain4>()
      && physical->DisplayQueue() == fixture.application_queue.Get() && fixture.creations == 1;
  check(relayed, "the opt-in relay exposes a separate DXGI receiver on the retained physical chain and queue");
  if (!relayed) return;
  UINT initial_latency = 0;
  UINT repeated_latency = 0;
  const auto initial_latency_result = relay->GetMaximumFrameLatency(&initial_latency);
  const auto repeated_latency_result = relay->GetMaximumFrameLatency(&repeated_latency);
  check(initial_latency_result == S_OK && repeated_latency_result == S_OK
            && initial_latency == description.BufferCount && repeated_latency == initial_latency,
        "SDK initialization can read the virtual default twice before acquiring the writer");
  UINT virtual_latency = 0;
  const bool latency_configured = relay->SetMaximumFrameLatency(1) == S_OK
      && relay->GetMaximumFrameLatency(&virtual_latency) == S_OK && virtual_latency == 1;
  check(latency_configured, "SDK initialization can set and read back a one-slot virtual limit before handoff");
  const std::unique_ptr<void, decltype(&CloseHandle)> capacity(relay->GetFrameLatencyWaitableObject(), &CloseHandle);
  check(capacity != nullptr && WaitForSingleObject(capacity.get(), 0) == WAIT_OBJECT_0,
        "SDK initialization obtains a signaled virtual waitable without the physical writer");
  check(fixture.physical_latency == Fixture::PHYSICAL_LATENCY && fixture.physical_latency_sets == 0
            && fixture.physical_latency_gets == 0 && fixture.physical_latency_waitables == 0,
        "virtual latency setup leaves the original physical limit and waitable untouched");
  check(relay->Present(0, 0) == DXGI_ERROR_INVALID_CALL && fixture.CallCount() == 0,
        "the relay cannot submit before the original writer transfers ownership");
  if (!latency_configured || capacity == nullptr) return;
  const bool transferred = physical->ChangeWriter(&previous_writer, &sdk_writer);
  check(transferred, "the retained physical chain grants the relay its single writer");
  if (!transferred) return;

  const UINT initial_index = relay->GetCurrentBackBufferIndex();
  check(relay->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED && fixture.CallCount() == 1
            && fixture.presented == 0 && relay->GetCurrentBackBufferIndex() == initial_index,
        "TEST returns the physical status and consumes neither buffer");
  // Hold the display queue ahead of the copy. The public Present result can
  // succeed while its read still occupies the SDK's virtual capacity.
  const auto release_reads = [](ID3D12Fence* fence) { fence->Signal(1); };
  std::unique_ptr<ID3D12Fence, decltype(release_reads)> hold(fixture.block_old.Get(), release_reads);
  const bool read_held = SUCCEEDED(fixture.display_queue->Wait(hold.get(), 1));
  check(read_held, "the display queue holds the first relay read");
  if (!read_held) return;
  check(fixture.AdmitTagged(Output::NEW_INTERPOLATION, 0, 0, relay.Get()) == S_OK
            && fixture.CallCount() == 2 && fixture.presented == 1
            && relay->GetCurrentBackBufferIndex() == (initial_index + 1) % description.BufferCount,
        "successful SDK Present1 returns after one physical acceptance and advances once");
  const UINT base_index = relay->GetCurrentBackBufferIndex();
  constexpr uint64_t first_read_retired = 1;
  check(SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), first_read_retired))
            && fixture.display_progress->GetCompletedValue() < first_read_retired
            && WaitForSingleObject(capacity.get(), 0) == WAIT_TIMEOUT,
        "one unretired read consumes the one-slot limit after physical acceptance");
  check(fixture.AdmitTagged(Output::NEW_SDK_BASE, 0, DXGI_PRESENT_DO_NOT_WAIT, relay.Get())
            == DXGI_ERROR_WAS_STILL_DRAWING && fixture.CallCount() == 2 && fixture.presented == 1
            && relay->GetCurrentBackBufferIndex() == base_index,
        "virtual DO_NOT_WAIT backpressure leaves the late base pending before physical submission");
  const auto released = hold->Signal(1);
  if (SUCCEEDED(released)) {
    static_cast<void>(hold.release());
  }
  const bool capacity_restored = SUCCEEDED(released) && WaitForSingleObject(capacity.get(), 4000) == WAIT_OBJECT_0
      && handoff::Await([&] { return fixture.display_progress->GetCompletedValue() == first_read_retired; });
  check(capacity_restored, "retiring the read signals the same SDK waitable and restores capacity");
  if (!capacity_restored) return;

  HRESULT late_base = E_PENDING;
  std::jthread late_callback([&] {
    late_base = fixture.AdmitTagged(Output::NEW_SDK_BASE, 0, DXGI_PRESENT_DO_NOT_WAIT, relay.Get());
  });
  late_callback.join();
  check(late_base == DXGI_ERROR_WAS_STILL_DRAWING && fixture.CallCount() == 3 && fixture.presented == 1
            && relay->GetCurrentBackBufferIndex() == base_index,
        "a late base returns the actual DO_NOT_WAIT refusal and retains its buffer");
  constexpr uint64_t retry_ready = 2;
  const bool retired = SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), retry_ready))
      && handoff::Await([&] { return fixture.display_progress->GetCompletedValue() == retry_ready; });
  check(retired, "the rejected base's issued display copy retires before the retry");
  if (!retired) return;
  check(fixture.AdmitTagged(Output::NEW_SDK_BASE, 0, DXGI_PRESENT_DO_NOT_WAIT, relay.Get()) == S_OK
            && fixture.CallCount() == 4 && fixture.presented == 2
            && relay->GetCurrentBackBufferIndex() == (base_index + 1) % description.BufferCount,
        "retrying the same late base accepts it once and advances once");
  check(relay->Present(1, 0) == S_OK && fixture.CallCount() == 5 && fixture.presented == 3,
        "plain Present also forwards exactly once with its physical result");

  const std::array expected{
      Fixture::PhysicalCall{0, DXGI_PRESENT_TEST, Output::BASE, false},
      Fixture::PhysicalCall{0, 0, Output::NEW_INTERPOLATION, true},
      Fixture::PhysicalCall{0, DXGI_PRESENT_DO_NOT_WAIT, Output::NEW_SDK_BASE, true},
      Fixture::PhysicalCall{0, DXGI_PRESENT_DO_NOT_WAIT, Output::NEW_SDK_BASE, true},
      Fixture::PhysicalCall{1, 0, Output::BASE, false}};
  {
    std::scoped_lock lock(fixture.calls_mutex, fixture.output_mutex);
    check(fixture.calls == expected && fixture.physical_outputs[0] == Output::NEW_INTERPOLATION
              && fixture.physical_outputs[1] == Output::NEW_SDK_BASE && fixture.physical_outputs[2] == Output::BASE,
          "the retained chain sees the ordered DXGI calls and no duplicate accepted base");
  }
  check(timing->ReadPacingOwner() == handoff::backend::PacingOwner::UNCONFIRMED,
        "the untyped DXGI relay does not publish a pacing owner");
}

}  // namespace standalone_xefg_sdk_relay_cases
