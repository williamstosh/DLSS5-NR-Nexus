/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3dcompiler.h>

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <mutex>
#include <utility>

#include "../temporal/scene_depth_request_dx12.hpp"
#include "../temporal/standalone_camera_events.hpp"
#include "d3d12_test_gpu.hpp"

namespace scene_depth_dx12_cases {

// Load the plane through the same SRV format the consumer selects. The
// readback of the content tiles alone cannot prove that this view is legal.
struct PlaneProbe {
  static constexpr UINT EDGE = 8;
  static constexpr UINT BYTES = EDGE * EDGE * sizeof(float);
  d3d12_test::Gpu& gpu;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> signature;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptors;
  Microsoft::WRL::ComPtr<ID3D12Resource> output, readback, zeros;

  explicit PlaneProbe(d3d12_test::Gpu& device) : gpu(device) {
    using d3d12_test::Check;
    constexpr char source[] = R"(
      Texture2D<float> depth : register(t0);
      RWByteAddressBuffer result : register(u0);
      [numthreads(8, 8, 1)]
      void CS(uint3 id : SV_DispatchThreadID) {
        result.Store((id.y * 8 + id.x) * 4, asuint(depth.Load(int3(id.xy, 0))));
      }
    )";
    const D3D12_DESCRIPTOR_RANGE range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1};
    const D3D12_ROOT_PARAMETER parameters[] = {
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &range}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV, .Descriptor = {0, 0}}};
    const D3D12_ROOT_SIGNATURE_DESC root{.NumParameters = 2, .pParameters = parameters};
    Microsoft::WRL::ComPtr<ID3DBlob> serialized, shader;
    Check(SUCCEEDED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "CS", "cs_5_0", 0, 0, &shader, nullptr))
          && SUCCEEDED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr))
          && SUCCEEDED(gpu.device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                                      IID_PPV_ARGS(&signature))), "compile depth SRV load");
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pso{.pRootSignature = signature.Get(),
        .CS = {shader->GetBufferPointer(), shader->GetBufferSize()}};
    const D3D12_DESCRIPTOR_HEAP_DESC table{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 1,
                                           .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = BYTES, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    Check(SUCCEEDED(gpu.device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)))
          && SUCCEEDED(gpu.device->CreateDescriptorHeap(&table, IID_PPV_ARGS(&descriptors)))
          && SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&output))), "depth plane probe resources");
    readback = gpu.Buffer(BYTES, D3D12_HEAP_TYPE_READBACK);
    zeros = gpu.Buffer(BYTES, D3D12_HEAP_TYPE_UPLOAD);
    const D3D12_RANGE empty{0, 0};
    void* data = nullptr;
    Check(SUCCEEDED(zeros->Map(0, &empty, &data)), "initial depth probe contents");
    std::memset(data, 0, BYTES);
    zeros->Unmap(0, nullptr);
  }

  static bool Matches(float value, UINT x, DXGI_FORMAT view) {
    const float tolerance = view == DXGI_FORMAT_R16_UNORM ? 1.f / 65535.f : 1.f / 16777215.f;
    return std::abs(value - (x < EDGE / 2 ? .5f : .25f)) <= tolerance;
  }

  void Load(ID3D12Resource* texture, DXGI_FORMAT expected) const {
    using d3d12_test::Check;
    const auto format = renodx::addons::dlss5::temporal_backend::dx12::NativeDepthSrvFormat(texture->GetDesc());
    Check(format == expected, "the native consumer selects the depth plane format");
    const D3D12_SHADER_RESOURCE_VIEW_DESC srv{.Format = format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, .Texture2D = {.MipLevels = 1}};
    gpu.device->CreateShaderResourceView(texture, &srv, descriptors->GetCPUDescriptorHandleForHeapStart());
    ID3D12DescriptorHeap* heaps[]{descriptors.Get()};
    // Each dispatch must replace invalid contents, even if the preceding
    // DSV had the same pixel values in a different representation.
    gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.list->CopyBufferRegion(output.Get(), 0, zeros.Get(), 0, BYTES);
    gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gpu.list->SetDescriptorHeaps(1, heaps);
    gpu.list->SetComputeRootSignature(signature.Get());
    gpu.list->SetPipelineState(pipeline.Get());
    gpu.list->SetComputeRootDescriptorTable(0, descriptors->GetGPUDescriptorHandleForHeapStart());
    gpu.list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
    gpu.list->Dispatch(1, 1, 1);
    gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.list->CopyBufferRegion(readback.Get(), 0, output.Get(), 0, BYTES);
    gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gpu.Submit(d3d12_test::Gpu::SubmissionOwner::NATIVE_HOOK);
    const D3D12_RANGE range{0, BYTES}, written{0, 0};
    void* data = nullptr;
    Check(SUCCEEDED(readback->Map(0, &range, &data)), "map depth SRV loads");
    std::array<float, EDGE * EDGE> values;
    std::memcpy(values.data(), data, BYTES);
    readback->Unmap(0, &written);
    for (UINT i = 0; i < values.size(); ++i) Check(Matches(values[i], i % EDGE, format), "actual depth SRV Load");
  }

  static void ReadTile(const renodx::addons::dlss5::scene_feed::dx12::DepthRead& read, DXGI_FORMAT view) {
    using d3d12_test::Check;
    const auto& samples = read.tiles;
    const D3D12_RANGE range{0, samples.Size()}, written{0, 0};
    void* data = nullptr;
    Check(samples.view == view && samples.columns == 1 && samples.rows == 1
          && SUCCEEDED(read.packet->depth_samples->Map(0, &range, &data)), "map plane-zero tile");
    bool valid = true;
    for (UINT y = 0; y < EDGE; ++y) {
      const auto* row = static_cast<const uint8_t*>(data) + y * samples.layout.Footprint.RowPitch;
      for (UINT x = 0; x < EDGE; ++x) {
        float z;
        valid &= ::scene_feed::census_policy::DepthOf(view, row + x * samples.TexelBytes(), z) && Matches(z, x, view);
      }
    }
    read.packet->depth_samples->Unmap(0, &written);
    Check(valid, "the copied plane samples match shader-visible depth across each row");
  }
};

inline void Run(d3d12_test::Gpu& gpu) {
  namespace backend = renodx::addons::dlss5::temporal_backend;
  namespace camera = backend::standalone_camera_source;
  namespace runtime = renodx::addons::dlss5::internal;
  namespace queue = renodx::addons::dlss5::native_guide_queue;
  namespace scene = renodx::addons::dlss5::scene_feed::dx12;
  namespace discovery_gate = renodx::addons::dlss5::scene_feed;
  namespace tracker = renodx::addons::dlss5::submission;
  using Microsoft::WRL::ComPtr;
  using d3d12_test::Check;
  using Submission = d3d12_test::Gpu::SubmissionOwner;
  static_assert(!scene::DepthReadState(D3D12_RESOURCE_STATE_COMMON));
  static_assert(!scene::DepthReadState(D3D12_RESOURCE_STATE_DEPTH_WRITE));
  static_assert(!scene::DepthReadState(D3D12_RESOURCE_STATE_COPY_SOURCE));
  static_assert(scene::DepthReadState(D3D12_RESOURCE_STATE_DEPTH_READ));
  const auto state = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  const auto frontend = std::make_shared<queue::GuideFrontend>(41, 7);
  const auto configuration = runtime::configuration_generation.load();
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Width = 8, .Height = 8, .DepthOrArraySize = 1, .MipLevels = 1,
      .Format = DXGI_FORMAT_R32_TYPELESS, .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
  ComPtr<ID3D12Resource> depth;
  ComPtr<ID3D12DescriptorHeap> views;
  const D3D12_DESCRIPTOR_HEAP_DESC view_heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1};
  Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&depth)))
        && SUCCEEDED(gpu.device->CreateDescriptorHeap(&view_heap, IID_PPV_ARGS(&views))), "scene DSV allocation");
  {
    // Exercise the same optional creation hook and private metadata as the
    // FSR2 observer. No alias is submitted and these resources are never drawn.
    namespace hooks = runtime::native_renderer_hook;
    namespace renderer = runtime::native_renderer;
    const auto size = gpu.device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    Check(size && size != UINT64_MAX, "DSV heap footprint");
    D3D12_HEAP_DESC layout{.SizeInBytes = 2 * size, .Properties = heap, .Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES};
    ComPtr<ID3D12Heap> memory;
    Check(SUCCEEDED(gpu.device->CreateHeap(&layout, IID_PPV_ARGS(&memory))), "placed DSV heap");
    std::array<ComPtr<ID3D12Resource>, 3> images;
    {
      const std::unique_lock installed(hooks::mutex);
      const bool existing = hooks::Placed::original != nullptr;
      hooks::ObserveOptional<hooks::Placed>(gpu.device.Get());
      bool made = true;
      for (size_t i = 0; i < images.size(); ++i) {
        made &= SUCCEEDED(gpu.device->CreatePlacedResource(memory.Get(), i == 1 ? size : 0, &desc,
            D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&images[i])));
      }
      if (!existing) hooks::Detach<hooks::Placed>();
      Check(made, "create two overlapping DSVs and an adjacent allocation");
    }
    ::scene_feed::order::Placement data;
    UINT bytes = sizeof(data);
    Check(SUCCEEDED(images[0]->GetPrivateData(renderer::kPlacement, &bytes, &data)) && bytes == sizeof(data)
              && data.heap == memory.Get() && !data.bytes, "creation only stores identity and offset");
    const auto adjacent = renderer::PlacementOf(images[1].Get());
    Check(adjacent.offset == size && adjacent.bytes == size && !renderer::PlacementOf(depth.Get()).Known(),
          "placed range uses the driver size, committed DSV has no placement");
    runtime::embedded_fsr2::Recording recording;
    recording.final_image = images[0].Get();
    recording.built.Alias(nullptr, images[1].Get(), renderer::PlacementOf, &recording.final_image);
    Check(recording.final_image == images[0].Get(), "adjacent DSV survives incoming alias");
    recording.built.Alias(nullptr, images[2].Get(), renderer::PlacementOf, &recording.final_image);
    Check(!recording.final_image && SUCCEEDED(images[0]->GetPrivateData(renderer::kPlacement, &bytes, &data))
              && data.bytes == size, "overlap retires held image and caches the placed size");
  }
  const auto dsv = views->GetCPUDescriptorHandleForHeapStart();
  const D3D12_DEPTH_STENCIL_VIEW_DESC view{.Format = DXGI_FORMAT_D32_FLOAT, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
  gpu.device->CreateDepthStencilView(depth.Get(), &view, dsv);
  auto color_desc = desc;
  color_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  color_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  ComPtr<ID3D12Resource> color;
  Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &color_desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&color)))
        && camera::internal::WholeDepthTarget(depth->GetDesc(), color->GetDesc()), "scene depth and displayed color geometry");
  ComPtr<ID3D12CommandQueue> other;
  const D3D12_COMMAND_QUEUE_DESC direct{};
  Check(SUCCEEDED(gpu.device->CreateCommandQueue(&direct, IID_PPV_ARGS(&other))), "second depth queue");
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> producer, trailing;
  Check(SUCCEEDED(gpu.device->CreateCommandAllocator(direct.Type, IID_PPV_ARGS(&allocator)))
        && SUCCEEDED(gpu.device->CreateCommandList(0, direct.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&trailing)))
        && SUCCEEDED(trailing->Close())
        && SUCCEEDED(gpu.device->CreateCommandList(0, direct.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&producer))),
        "scene depth producer and following list");

  const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {depth.Get(), 0, D3D12_RESOURCE_STATE_DEPTH_WRITE, state}};
  const auto unarmed = [&](ID3D12CommandQueue* owner, uint64_t serial, scene::DepthPool& pool,
                           D3D12_RESOURCE_STATES final_state) {
    auto transition = barrier;
    transition.Transition.StateAfter = final_state;
    producer->ResourceBarrier(1, &transition);
    // Even a valid recording and a matching queue cannot authorize the copy
    // without a live observer window at Execute.
    const auto close = reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*)>(runtime::real_native_cmd_close);
    Check(close && SUCCEEDED(close(producer.Get())), "scene depth native close");
    const runtime::InjectedCommandScope injected;
    Check(!scene::RegisterDepthRead(producer.Get(), owner, frontend, color.Get(), final_state, serial, configuration, pool)
          && !scene::RegisterDepthRead(producer.Get(), owner, frontend, depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                      serial, configuration, pool), "scene depth rejects unrelated resources and write states");
    auto read = scene::RegisterDepthRead(producer.Get(), owner, frontend, depth.Get(), final_state, serial, configuration, pool);
    tracker::ObserveCommandListClose(producer.Get());
    Check(!read.Resolve(owner, depth.Get(), configuration), "unsubmitted scene depth is not readable");
    return read;
  };
  ID3D12CommandList* batch[]{producer.Get(), trailing.Get()};
  const auto clear = [&](float z) {
    gpu.list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, z, 0, 0, nullptr);
    gpu.Submit(Submission::NATIVE_HOOK);
  };
  const auto reset = [&](bool prune = true) {
    Check(SUCCEEDED(producer->Reset(allocator.Get(), nullptr)), "reset depth recording after its last use");
    if (prune) tracker::PruneCompletedGenerations();
  };
  for (const bool wrong_queue : {true, false}) {
    clear(.125f);
    scene::DepthPool isolated;
    const auto read = unarmed(wrong_queue ? other.Get() : gpu.queue.Get(), wrong_queue ? 1 : 2, isolated, state);
    Check(static_cast<bool>(read), "unarmed test creates a physical reader");
    gpu.queue->ExecuteCommandLists(1, batch);
    Check(!read.packet->forwarded_with_receipt.load() && !read.Resolve(gpu.queue.Get(), depth.Get(), configuration),
          "an unarmed reader cannot append on the wrong queue or its own queue");
    gpu.Transition(depth.Get(), state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpu.Submit(Submission::NATIVE_HOOK);
    if (wrong_queue) reset();
  }

  const bool had_copy_hooks = runtime::mixed_copy_hooks_installed;
  const bool had_source_hooks = runtime::present_source_hooks::Barriers::hook.target != nullptr;
  Check(runtime::InstallMixedPresentCopyHooks(producer.Get()) && runtime::RendererWritesCovered(producer.Get()),
        "depth snapshots require the native copy, clear and render pass observers");
  const auto source = camera::internal::NativeQueueIdentity(gpu.queue.Get());
  const auto displayed = reinterpret_cast<uintptr_t>(color.Get());
  backend::StandaloneSourceFrame frame{.frontend = frontend->frontend,
      .application_color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get())),
      .buffer_generation = frontend->generation, .application_attempt = 11,
      .source_epoch = 4, .source_sequence = 2, .complete_scene = true};
  auto sdk_depth = gpu.Texture(8, 8, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  auto wrong_color = gpu.Texture();
  runtime::PresentGuideSet sdk;
  auto pool = std::make_shared<scene::DepthPool>();
  std::weak_ptr<queue::GuideReadPacket> flat_lease;
  ComPtr<ID3D12Resource> flat_depth, flat_samples;
  ComPtr<ID3D12CommandAllocator> flat_allocator;
  ComPtr<ID3D12GraphicsCommandList> flat_reader;
  ComPtr<ID3D12Resource> offscreen;
  const auto identify = +[](ID3D12Resource* target) -> uint64_t { return runtime::native_renderer::Texture(target).image; };
  enum class Case { REVOKED, TRAILING, TOGGLED, SDK, FLAT, SCENE, ROTATE, COPY, REGION, PARTIAL, OVERWRITE, FORMAT };
  const auto forward_color = [&](Case test) {
    auto* list = producer.Get();
    Check(runtime::PresentSourceUnpredicated(list), "native Reset establishes unpredicated color writes");
    runtime::Transition(list, offscreen.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    runtime::Transition(list, color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    // Only the actual forwarded command can link the geometry target to the displayed buffer.
    if (test == Case::REGION || test == Case::PARTIAL) {
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = offscreen.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_BOX box{0, 0, 0, test == Case::PARTIAL ? 7u : 8u, 8, 1};
      list->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
    } else {
      list->CopyResource(color.Get(), offscreen.Get());
    }
    if (test == Case::OVERWRITE) {
      runtime::Transition(list, wrong_color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      list->CopyResource(color.Get(), wrong_color.Get());
      runtime::Transition(list, wrong_color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    }
    runtime::Transition(list, offscreen.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    runtime::Transition(list, color.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  };
  const auto observe = [&](Case test, const std::weak_ptr<queue::GuideReadPacket>* retiring = nullptr) -> scene::FrameDepth {
    const auto resource = reinterpret_cast<uintptr_t>(depth.Get());
    const auto generation = runtime::AdaptiveResourceGeneration(depth.Get());
    auto transition = barrier;
    transition.Transition.pResource = depth.Get();
    const bool broken = test == Case::PARTIAL || test == Case::OVERWRITE;
    const bool transfer = test == Case::COPY || test == Case::REGION || broken;
    auto& observer = camera::observer;
    std::shared_ptr<runtime::StandaloneCameraQueueOrder> empty;
    Check(!observer.Enabled() && !observer.DepthArmed()
          && runtime::standalone_camera_queue_order.compare_exchange_strong(
              empty, std::make_shared<runtime::StandaloneCameraQueueOrder>(gpu.queue.Get())),
          "scene depth fixture requires an idle camera observer");
    struct ReleaseObserver {
      camera::DeviceQueue source;
      ~ReleaseObserver() { runtime::ForgetStandaloneCameraSource(source); }
    } release{source};

    // Synthetic viewport, PSO and geometry events stand in for a game draw.
    // Both frames reach the observer only through the real native queue hook.
    camera::FrameTarget target{.source = source, .frame = {.epoch = frame.source_epoch, .sequence = frame.source_sequence - 1},
                                .viewport = {.width = 8.f, .height = 8.f}};
    const auto draw = [&](uint64_t list) {
      observer.BindViewport(list, target.viewport);
      observer.BindDepth(list, dsv.ptr, resource, camera::internal::HoldDepth(resource));
      observer.DrawGeometry(list);
    };
    const auto first = observer.Activate(source, false);
    const auto warm = reinterpret_cast<uintptr_t>(gpu.list.Get());
    observer.AddList(warm, warm, source.device, camera::internal::ListKind::D12_DIRECT);
    gpu.list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, .25f, 0, 0, nullptr);
    draw(warm);
    observer.CloseList(warm);
    gpu.Submit(Submission::NATIVE_HOOK);
    const auto previous = observer.SealFrame(first, target);
    const auto token = observer.Activate(source, false);
    auto request = std::make_shared<scene::DepthRequest>();
    request->queue = gpu.queue;
    request->frontend = frontend;
    request->pool = pool;
    request->configuration = configuration;
    Check(previous && observer.ArmDepth(token, *previous, generation, std::array{displayed}, request, transfer ? identify : nullptr),
          "only the previous submitted unique view can arm the current request");
    const auto list = reinterpret_cast<uintptr_t>(producer.Get());
    observer.AddList(list, list, source.device, camera::internal::ListKind::D12_DIRECT);
    reset(test != Case::ROTATE);
    observer.ResetList(list);
    observer.DepthClearView(list, resource, dsv.ptr);
    camera::NativeDepthClear(producer.Get(), dsv, D3D12_CLEAR_FLAG_DEPTH, 0.f, 0);
    observer.DepthPipeline(list, true);
    observer.DepthScissor(list, 8, 8);
    const auto geometry = transfer ? reinterpret_cast<uintptr_t>(offscreen.Get()) : displayed;
    const auto allocation = observer.OffscreenAllocation(list, geometry);
    Check(transfer ? allocation == identify : !allocation, "only an offscreen geometry target needs an allocation identity");
    observer.DepthTargets(list, resource, dsv.ptr, geometry, 8, 8, allocation ? allocation(offscreen.Get()) : 0);
    draw(list);
    camera::NativeDepthDraw(producer.Get(), 3, 1, true);
    {
      // A half-width clear emulates the synthetic draw's pixel writes.
      // Feed the exact transition once, regardless of installed source hooks.
      const runtime::InjectedCommandScope injected;
      const D3D12_RECT left{0, 0, 4, 8};
      if (test != Case::FLAT) producer->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, .5f, 0, 1, &left);
      producer->ResourceBarrier(1, &transition);
    }
    camera::NativeDepthBarriers(producer.Get(), 1, &transition);
    if (transfer) forward_color(test);
    if (test == Case::SDK) {
      runtime::PresentStream stream;
      stream.temporal_frontend = frontend->frontend;
      stream.standalone_dx12_queue = gpu.queue;
      stream.standalone_dx12_buffer_generation = frontend->generation;
      stream.standalone_dx12_guide_frontend = frontend;
      sdk.serial = 47;
      sdk.device_identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
      sdk.sr_configuration = configuration;
      sdk.sr_recording = tracker::ObserveRecording(producer.Get());
      sdk.depth = sdk_depth.Get();
      tracker::SetRecordingOwner(producer.Get(), tracker::RecordingOwner::kBorrowedGame);
      tracker::TrackUse(producer.Get(), &sdk, tracker::UseKind::kIndependentGuide);
      runtime::RegisterPresentGuideRead(&sdk, producer.Get(), stream, frame.application_color);
      Check(sdk.dx12_guide_read && sdk.dx12_guide_read->depth, "register the SDK reader before Close");
    }
    observer.CloseList(list);
    Check(SUCCEEDED(producer->Close()), "close the observed scene depth producer");
    const auto [identity, recording] = tracker::RecordingIdentity(producer.Get());
    std::shared_ptr<queue::GuideReadPacket> packet;
    std::shared_ptr<tracker::RecordingStatus> status;
    {
      const std::lock_guard lock(tracker::tracker_mutex);
      const auto submitted = tracker::tracked_lists.find(identity);
      if (submitted != tracker::tracked_lists.end() && submitted->second.generations.contains(recording)) {
        const auto& tracked = submitted->second.generations.at(recording);
        packet = tracked.GuideRead();
        status = tracked.status;
      }
    }
    if (broken) {
      Check(!packet, "a partial or overwritten color copy cannot register a depth reader at Close");
      gpu.queue->ExecuteCommandLists(1, batch);
      target.frame.sequence = frame.source_sequence;
      const auto current = observer.SealFrame(token, target);
      Check(current && !request->Confirm(*current, generation, color.Get(), frame, configuration).read,
            "the current camera survives a broken copy without authorizing depth delivery");
      return {};
    }
    Check(status && packet && packet->depth && !packet->forwarded_with_receipt.load()
          && (test == Case::SDK ? packet == sdk.dx12_guide_read : packet->scene_depth && packet->capture_serial == token),
          "Close registers the eligible reader without granting a queue receipt");
    if (retiring) {
      const auto prior = retiring->lock();
      Check(prior && prior->depth != packet->depth, "Reset without a Present prune cannot recycle a snapshot at Close");
    }
    if (test == Case::SCENE) {
      Check(flat_lease.expired() && packet->depth == flat_depth && packet->depth_samples == flat_samples
            && packet->allocator == flat_allocator && packet->reader == flat_reader,
            "a new packet reuses the retired flat frame's storage and command objects");
#if defined(NR_NEXUS_DEV_CONTROL)
      Check(packet->reused_resources, "DEV identifies reuse on the new recording");
#endif
    }
    if (test == Case::REVOKED) observer.InvalidateDepthRecording(list);
    if (test == Case::TOGGLED || test == Case::SDK) discovery_gate::SetEnabled(false);
    if (test == Case::TOGGLED) discovery_gate::SetEnabled(true);
    gpu.queue->ExecuteCommandLists(test == Case::TRAILING ? 2 : 1, batch);
    if (test == Case::SDK) discovery_gate::SetEnabled(true);
    const bool copied = test == Case::SCENE || test == Case::FLAT || test == Case::ROTATE || test == Case::FORMAT || transfer;
    Check(packet->forwarded_with_receipt.load() == (copied || test == Case::SDK),
          "Execute revalidates the recording, generation and batch tail while preserving SDK priority even when disabled");
    target.frame.sequence = frame.source_sequence;
    const auto current = observer.SealFrame(token, target);
    if (!copied) {
      Check(!current || !request->Confirm(*current, generation, color.Get(), frame, configuration).read,
            "a revoked, non-tail or SDK-owned recording cannot deliver scene depth");
      return {};
    }
    {
      // Only the test waits. The real receipt must cover the reader and its
      // depth samples before Confirm can inspect the private contents.
      const runtime::InjectedCommandScope injected;
      gpu.Submit(Submission::NATIVE_HOOK);
    }
    Check(current && tracker::NativeRecordingReceipt(*status, packet.get()).state == tracker::SubmissionProofState::kComplete,
          "the exact native submission completed before scene depth inspection");
    if (test == Case::FLAT) {
      flat_lease = packet;
      flat_depth = packet->depth;
      flat_samples = packet->depth_samples;
      flat_allocator = packet->allocator;
      flat_reader = packet->reader;
      Check(!request->Confirm(*current, generation, color.Get(), frame, configuration).read,
            "a submitted but constant depth plane cannot become scene depth");
      return {};
    }
    Check(!request->Confirm(*current, generation + 1, color.Get(), frame, configuration).read
          && !request->Confirm(*current, generation, wrong_color.Get(), frame, configuration).read,
          "confirmation checks the displayed color and current allocation generation");
    auto confirmed = request->Confirm(*current, generation, color.Get(), frame, configuration);
    Check(confirmed.read.packet == packet && confirmed.source.reversed && confirmed.source.state == state
          && confirmed.source.producer == list && confirmed.source.surface.depth_resource == resource
          && confirmed.source.copied_generation == (transfer ? identify(color.Get()) : 0)
          && confirmed.source.frame == current->frame, "confirm the current frame's real depth receipt and convention");
    return confirmed;
  };
  for (const auto test : {Case::REVOKED, Case::TRAILING, Case::TOGGLED, Case::SDK, Case::FLAT}) {
    observe(test);
    gpu.Transition(depth.Get(), state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpu.Submit(Submission::NATIVE_HOOK);
  }
  Check(!flat_lease.expired(), "a completed but replayable producer still owns its snapshot");
  const auto confirmed = observe(Case::SCENE);
  Check(!camera::observer.Enabled() && !camera::observer.DepthArmed() && !runtime::standalone_camera_queue_order.load(),
        "release all fixture camera ownership");
  const auto& read = confirmed.read;
  auto* snapshot = confirmed.Resolve(gpu.queue.Get(), color.Get(), configuration, frame);
  auto wrong_frame = frame;
  ++wrong_frame.source_sequence;
  Check(snapshot && snapshot != depth.Get() && snapshot == read.packet->depth.Get()
        && !confirmed.Resolve(gpu.queue.Get(), color.Get(), configuration, wrong_frame)
        && !confirmed.Resolve(gpu.queue.Get(), wrong_color.Get(), configuration, frame)
        && !read.Resolve(gpu.queue.Get(), color.Get(), configuration)
        && !read.Resolve(other.Get(), depth.Get(), configuration)
        && !read.Resolve(gpu.queue.Get(), depth.Get(), configuration + 1),
        "scene depth receipt is local to the source, queue and configuration");
  const auto original = gpu.CreateTextureTransfer(depth.Get());
  const auto copied = gpu.CreateTextureTransfer(snapshot);
  const auto check_pixels = [&](const d3d12_test::TextureTransfer& transfer, float expected) {
    const auto bytes = gpu.ReadTexture(transfer);
    Check(bytes.size() == 8 * 8 * sizeof(float), "scene depth extent");
    for (size_t offset = 0; offset < bytes.size(); offset += sizeof(float)) {
      float pixel;
      std::memcpy(&pixel, bytes.data() + offset, sizeof(pixel));
      const bool left = (offset / sizeof(float)) % 8 < 4;
      Check(pixel == (left ? .5f : expected), "scene depth actual readback");
    }
  };
  {
    // Only the companion is mocked. GuideSubmission records and submits a
    // real read of the resolved snapshot through its own command list.
    namespace client = backend::client;
    static thread_local D3D12_TEXTURE_COPY_LOCATION sink{};
    auto companion = std::make_shared<client::Module>();
    companion->create = +[](const backend::CreateDx12* info, void** output) noexcept {
      *output = info->device;
      return backend::Result::READY;
    };
    companion->record_shared_guides = +[](void*, const backend::FrameDx12* input, backend::AmdFlowRefinement,
        backend::OutputDx12* output, backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12*,
        backend::StandaloneDepthPrefixDx12*, backend::DepthPolicy) noexcept {
      if (!sink.pResource || !input->native_depth || !input->native_depth_inverted) return backend::Result::INVALID_INPUT;
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = input->native_depth, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      constexpr auto readable = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      runtime::Transition(input->commands, input->native_depth, readable, D3D12_RESOURCE_STATE_COPY_SOURCE);
      input->commands->CopyTextureRegion(&sink, 0, 0, 0, &from, nullptr);
      runtime::Transition(input->commands, input->native_depth, D3D12_RESOURCE_STATE_COPY_SOURCE, readable);
      *origin = backend::MotionSourceDx12::UNAVAILABLE;
      *output = {.result = backend::Result::READY, .depth = input->native_depth,
                 .source_generation = input->source_generation, .source_sequence = input->source_sequence, .depth_ready = true};
      return output->result;
    };
    companion->commit = +[](void*, const backend::SubmittedDx12*) noexcept {};
    companion->destroy = +[](void*) noexcept {};
    struct RestoreCompanion {
      std::shared_ptr<client::Module> previous;
      ~RestoreCompanion() {
        const std::unique_lock lock(client::modules.mutex);
        client::modules.current = std::move(previous);
        sink = {};
      }
    } restore;
    {
      const std::unique_lock lock(client::modules.mutex);
      restore.previous = std::exchange(client::modules.current, companion);
    }
    sink = {.pResource = copied.readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = copied.footprint};
    client::GuideSubmission consumer;
    client::Delivery delivery;
    backend::FrameDx12 input{.color = color.Get(), .source_generation = frame.source_epoch, .source_sequence = frame.source_sequence};
    input.native_depth = snapshot;
    input.native_depth_inverted = confirmed.source.reversed;
    const auto owners = read.packet.use_count();
    Check(consumer.Submit(gpu.queue.Get(), input, {}, &delivery, nullptr, 0, nullptr, {}, nullptr, nullptr, {},
                          nullptr, nullptr, false, false, backend::DepthPolicy::FIXED_PLANE, false, false, false,
                          nullptr, nullptr, false, std::shared_ptr<ID3D12Resource>(read.packet, snapshot)),
          "submit a real WARP read through the mock companion");
    Check(read.packet.use_count() > owners, "the consumer slot owns the packet as well as the input resource");
    gpu.Submit(Submission::NATIVE_HOOK);
    Check(delivery.depth_binding == client::DepthBindingDx12::NATIVE && delivery.guides.depth == snapshot
          && delivery.fence && delivery.value && delivery.fence->GetCompletedValue() == delivery.value,
          "the consumer retained and read current scene depth on the same DIRECT queue");
    check_pixels(copied, .25f);
    consumer.ReleaseCompletedSceneDepth();
    Check(read.packet.use_count() == owners, "release the completed depth input before the guide ring wraps");
    runtime::PresentStream stream;
    stream.temporal_frontend = frame.frontend;
    stream.standalone_source = frame;
    stream.standalone_dx12_queue = gpu.queue;
    stream.standalone_dx12_buffer_generation = frame.buffer_generation;
    stream.standalone_dx12_guide_frontend = frontend;
    stream.standalone_depth12 = confirmed;
    const auto matches = [&] {
      return stream.MatchesSceneDepth12(delivery, frame.source_epoch, frame.source_sequence);
    };
    Check(!matches(), "a companion NATIVE tag alone does not authorize discovered depth");
    auto wrong_origin = delivery;
    wrong_origin.native_depth_source = displayed;
    Check(!stream.AttributeSceneDepth12(wrong_origin) && !wrong_origin.discovered_depth,
          "a different companion input cannot claim the depth snapshot");
    Check(stream.AttributeSceneDepth12(delivery) && matches()
          && runtime::StandaloneDepthSource(delivery) == renodx::addons::dlss5::scene_feed::Source::DISCOVERED,
          "NR and XeFG share the current discovered depth receipt");
    delivery.native_depth_inverted = false;
    Check(!matches(), "a consumer cannot use the other depth convention");
    delivery.native_depth_inverted = true;
    ++stream.standalone_source.application_attempt;
    Check(!matches(), "a new Present attempt cannot inherit discovered depth");
    stream.standalone_source = frame;
    Check(matches() && !stream.MatchesSceneDepth12(delivery, frame.source_epoch, frame.source_sequence + 1),
          "only the matching source frame can use scene depth");
    {
      stream.temporal_fg_owner = true;
      stream.temporal_source_new = stream.temporal_source.pair.continuous = true;
      backend::FrameDx12 partial{.color = color.Get(), .source_generation = frame.source_epoch,
          .source_sequence = frame.source_sequence, .visible_width = 8, .visible_height = 8};
      partial.native_motion = wrong_color.Get();
      runtime::SceneDepthTurn12 turn;
      client::GuideSubmission::NativeStates scene_states;
      auto held = turn.Bind(stream, gpu.queue.Get(), partial, scene_states);
      Check(held.get() == snapshot && partial.native_depth == snapshot && partial.native_depth_inverted
                && partial.native_motion == wrong_color.Get(), "FG can retain its motion and fill just the missing depth");
      const auto& plane = scene_states.candidates.views.depth;
      Check(!confirmed.source.field_key && plane.resource == snapshot && plane.key && plane.Readable()
                && !scene_states.candidates.depth_phase,
            "the confirmed private D keeps its own row identity without an attachment or a motion probe");
      partial.native_depth = sdk_depth.Get();
      client::GuideSubmission::NativeStates sdk_states;
      Check(!turn.Bind(stream, gpu.queue.Get(), partial, sdk_states) && partial.native_depth == sdk_depth.Get()
                && !sdk_states.candidates.views.depth.resource,
            "a supplied FG depth wins without entering the scene audit");
      partial.native_depth = nullptr;
      ++partial.source_sequence;
      Check(!turn.Bind(stream, gpu.queue.Get(), partial, sdk_states) && !partial.native_depth,
            "FG cannot borrow the wrong frame");
      stream.temporal_fg_owner = false;
    }
    // Exercise the ordinary lease without granting FG ownership. This is
    // the just-confirmed WARP packet, with a synthetic Present owner.
    stream.temporal_frontend = 0;
    stream.standalone_dx12_guide_frontend.reset();
    stream.standalone_dx12_buffer_generation = 0;
    stream.standalone_dx12_queue.Reset();
    stream.ordinary_depth_owner = frontend;
    stream.application_output = {.swapchain = 70, .device = 71, .generation = frame.buffer_generation};
    stream.temporal_source_new = true;
    stream.temporal_source.pair.continuous = true;
    runtime::OrdinaryPresentOwnerState ordinary;
    ordinary.attempt = {stream.application_output.swapchain, frame.application_attempt};
    ordinary.monitor_configuration = configuration;
    ordinary.output = stream.application_output;
    ordinary.swapchain = frame.frontend;
    ordinary.backbuffer = frame.application_color;
    ordinary.queue = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(gpu.queue.Get()));
    ordinary.pre_effects_full_color = ordinary.event_access.allowed = true;
    backend::FrameDx12 source{.color = color.Get(), .source_generation = frame.source_epoch,
        .source_sequence = frame.source_sequence, .visible_width = 8, .visible_height = 8};
    const auto resolve = [&] { return runtime::ResolveOrdinaryDepth12(stream, ordinary, gpu.queue.Get(), source); };
    Check(resolve() == snapshot && !matches(), "ordinary proof cannot impersonate a live FG frontend");
    stream.temporal_provider_consumer = true;
    Check(resolve() == snapshot, "a provider with no depth does not consume the ordinary lease");
    stream.temporal_provider_consumer = false;
    ++ordinary.attempt.serial;
    Check(!resolve(), "ordinary depth cannot outlive its Present attempt");
    --ordinary.attempt.serial;
    ++ordinary.monitor_configuration;
    Check(!resolve(), "a configuration change invalidates the sampled depth");
    --ordinary.monitor_configuration;
    ++source.source_sequence;
    Check(!resolve(), "a later application frame cannot borrow depth");
    --source.source_sequence;
    source.visible_x = 1;
    Check(!resolve(), "a cropped read requires its own depth mapping");
    source.visible_x = 0;
    ordinary.effects_may_have_written = true;
    Check(resolve() == snapshot, "color effects do not invalidate the saved application depth");
    ordinary.effects_may_have_written = false;
    source.native_depth = sdk_depth.Get();
    Check(!resolve(), "a supplied native depth takes priority");
    source.native_depth = nullptr;
    stream.temporal_source.pair.continuous = false;
    Check(!resolve(), "a discontinuous frame has no ordinary depth");
    stream.temporal_source.pair.continuous = true;
    Check(resolve() == snapshot, "restored ordinary owner and extent");

    // The mocked companion above reads but does not normalize. It must
    // never authorize binding the private R32 input in the user's NR block.
    auto ordinary_delivery = delivery;
    ordinary_delivery.discovered_depth = false;
    ordinary_delivery.native_depth_source = reinterpret_cast<uintptr_t>(snapshot);
    ordinary_delivery.guides.width = ordinary_delivery.guides.height = 8;
    const auto rejected_depth = [&](client::Delivery rejected) {
      auto* const guard = rejected.fence.Get();
      auto* const motion = rejected.guides.motion;
      const auto motion_ready = rejected.guides.motion_ready;
      stream.PublishOrdinaryDepth12(rejected);
      return !rejected.guides.depth_ready && !rejected.discovered_depth && rejected.native_depth
          && !rejected.native_depth_convention_known && rejected.depth_binding == client::DepthBindingDx12::UNAVAILABLE
          && runtime::StandaloneDepthSource(rejected) == discovery_gate::Source::NONE
          && rejected.fence.Get() == guard && rejected.value == delivery.value
          && rejected.guides.motion == motion && rejected.guides.motion_ready == motion_ready;
    };
    Check(rejected_depth(ordinary_delivery), "raw depth cannot become a published game guide");
    auto normalized = gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ordinary_delivery.guides.depth = normalized.Get();
    ordinary_delivery.guides.result = backend::Result::WARMING;
    Check(rejected_depth(ordinary_delivery), "a warming output cannot confirm ordinary consumption");
    ordinary_delivery.guides.result = backend::Result::READY;
    auto revoked = ordinary_delivery;
    revoked.native_depth_source = displayed;
    revoked.guides.motion = color.Get();
    revoked.guides.motion_ready = true;
    Check(rejected_depth(revoked), "failed input attribution retains motion and the GPU receipt");
    stream.PublishOrdinaryDepth12(ordinary_delivery);
    Check(ordinary_delivery.discovered_depth && !stream.ordinary_depth_delivered
          && stream.MatchesSceneDepth12(ordinary_delivery, frame.source_epoch, frame.source_sequence,
                                        gpu.queue.Get(), ordinary.attempt.serial)
          && !stream.MatchesSceneDepth12(ordinary_delivery, frame.source_epoch, frame.source_sequence,
                                         gpu.queue.Get(), ordinary.attempt.serial + 1),
          "only the current ordinary consumer accepts the simulated normalized result");
    runtime::PresentNrColorWrite written;
    written.scene_motion = discovery_gate::Source::AMD;
    written.scene_depth = discovery_gate::Source::DISCOVERED;
    written.motion_source = backend::MotionSourceDx12::AMD_ESTIMATED;
    stream.ConfirmOrdinaryNrDepth12(written);
    Check(!stream.ordinary_depth_delivered, "a reused edit cannot extend depth discovery");
    written.pass_count = 1;
    stream.ConfirmOrdinaryNrDepth12(written);
    Check(stream.ordinary_depth_delivered, "the matching submitted NR write extends depth discovery");
    std::cout << "PASS ordinary DX12 scene depth binding contract and rejection cases\n";
  }
  const auto verify = [&](float game_value) {
    gpu.Transition(depth.Get(), state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(depth.Get(), original);
    gpu.Transition(depth.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpu.Transition(snapshot, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(snapshot, copied);
    gpu.Transition(snapshot, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Submit(Submission::NATIVE_HOOK);
    check_pixels(original, game_value);
    check_pixels(copied, .25f);
  };
  verify(.25f);
  // A replay sees a different source value and must not overwrite an earlier
  // reader's target or republish its receipt as current scene evidence.
  clear(.75f);
  gpu.queue->ExecuteCommandLists(1, batch);
  Check(!confirmed.Resolve(gpu.queue.Get(), color.Get(), configuration, frame), "replayed producer invalidates the single-use proof");
  verify(.75f);
  reset();
  Check(!read.Resolve(gpu.queue.Get(), depth.Get(), configuration), "pruning cannot restore a replayed receipt");
  // The confirmed packet is still held here. Fill the other slots without
  // executing the unarmed recordings, then retire one lease at a time.
  std::array<scene::DepthRead, scene::DepthPool::CAPACITY - 1> occupied;
  uint64_t serial = 90;
  for (auto& held : occupied) {
    held = unarmed(gpu.queue.Get(), ++serial, *pool, state);
    Check(held && held.packet->depth.Get() != snapshot, "an outstanding consumer excludes its snapshot from reuse");
    reset();
  }
  Check(!unarmed(gpu.queue.Get(), ++serial, *pool, state), "a full pool skips the optional capture");
  reset();
  const auto released = occupied.front().packet->depth;
  occupied.front() = {};
  Check(!unarmed(other.Get(), ++serial, *pool, state), "an idle slot still belongs to its queue");
  reset();
  const auto changed = unarmed(gpu.queue.Get(), ++serial, *pool, D3D12_RESOURCE_STATE_DEPTH_READ);
  Check(changed && changed.packet->depth != released, "a different final barrier state rebuilds the free slot");
  reset();
  Check(SUCCEEDED(producer->Close()), "finish depth test recording");
  // Rotate three physical lists. The fixture's first prune after each Reset
  // runs in gpu.Submit, after the real Close, Execute and queue completion.
  pool = std::make_shared<scene::DepthPool>();
  std::array<ComPtr<ID3D12GraphicsCommandList>, 3> rotating{producer, trailing};
  Check(SUCCEEDED(gpu.device->CreateCommandList(0, direct.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&rotating[2])))
        && SUCCEEDED(rotating[2]->Close()), "third scene depth producer");
  std::array<std::weak_ptr<queue::GuideReadPacket>, 3> recent;
  std::array<ComPtr<ID3D12Resource>, 4> snapshots;
  for (size_t turn = 0; turn < 3 * rotating.size(); ++turn) {
    const auto index = turn % rotating.size();
    producer = rotating[index];
    batch[0] = producer.Get();
    ++frame.application_attempt;
    ++frame.source_sequence;
    auto& retired = recent[index];
    const auto next = observe(Case::ROTATE, turn >= rotating.size() ? &retired : nullptr);
    Check(retired.expired() && next.Resolve(gpu.queue.Get(), color.Get(), configuration, frame),
          "the prior recording retires at Present and every rotation delivers scene depth");
    retired = next.read.packet;
    auto& target = snapshots[turn % snapshots.size()];
    if (turn < snapshots.size()) {
      for (size_t i = 0; i < turn; ++i) {
        Check(snapshots[i] != next.read.packet->depth, "the fourth Close uses independent storage");
      }
      target = next.read.packet->depth;
    } else {
      Check(target == next.read.packet->depth, "reuse the retired slot without exceeding four snapshots");
    }
    gpu.Transition(depth.Get(), state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpu.Submit(Submission::NATIVE_HOOK);
  }
  for (auto& list : rotating) {
    Check(SUCCEEDED(list->Reset(allocator.Get(), nullptr)) && SUCCEEDED(list->Close()), "retire scene rotation");
  }
  tracker::PruneCompletedGenerations();
  for (const auto& lease : recent) Check(lease.expired(), "all rotated producer leases retire");
  std::cout << "PASS WARP+MOCK D3D12 scene depth observer, DIRECT receipt, flat depth rejection, frame binding, GuideSubmission read, SDK priority, revocation, replay isolation and bounded reuse\n";
  Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &color_desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&offscreen)))
        && runtime::InstallPresentSourceHooks(producer.Get()) && runtime::RendererWritesCovered(producer.Get()),
        "offscreen color and native source observation for the copy cases");
  const auto pixels = gpu.CreateTextureTransfer(color.Get());
  gpu.Write(offscreen.Get(), 0x55);
  gpu.Write(wrong_color.Get(), 0xaa);
  for (const auto test : {Case::COPY, Case::PARTIAL, Case::OVERWRITE, Case::REGION}) {
    gpu.Write(color.Get(), 0);
    gpu.Submit(Submission::NATIVE_HOOK);
    ++frame.application_attempt;
    ++frame.source_sequence;
    auto result = observe(test);
    const bool accepted = test == Case::COPY || test == Case::REGION;
    auto* resolved = result.Resolve(gpu.queue.Get(), color.Get(), configuration, frame);
    Check((resolved != nullptr) == accepted && !camera::observer.Enabled() && !camera::observer.DepthArmed()
          && !runtime::standalone_camera_queue_order.load(), "release the camera and resolve only an intact copy");
    if (accepted) {
      gpu.Transition(resolved, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(resolved, copied);
      gpu.Transition(resolved, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    gpu.Transition(depth.Get(), state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(color.Get(), pixels);
    gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Submit(Submission::NATIVE_HOOK);
    if (accepted) check_pixels(copied, .25f);
    if (test == Case::REGION) {
      discovery_gate::SetEnabled(false);
      discovery_gate::SetEnabled(true);
      Check(!result.Resolve(gpu.queue.Get(), color.Get(), configuration, frame),
            "reactivating discovery cannot revive a confirmed depth copy from an earlier generation");
    }
    const auto bytes = gpu.ReadTexture(pixels);
    Check(bytes.size() == 8 * 8 * 4, "forwarded color extent");
    for (size_t i = 0; i < bytes.size(); ++i) {
      const bool untouched = test == Case::PARTIAL && (i / 4) % 8 == 7;
      Check(bytes[i] == (untouched ? 0 : test == Case::OVERWRITE ? 0xaa : 0x55),
            "rejecting depth must preserve the actual forwarded color writes");
    }
    const std::weak_ptr<queue::GuideReadPacket> lease = result.read.packet;
    result = {};
    Check(lease.expired() != accepted, "only successful recordings own a replayable depth packet");
    reset();
    Check(SUCCEEDED(producer->Close()) && lease.expired(), "the recording retires after Reset and completion");
  }
  {
    const PlaneProbe probe(gpu);
    struct Format {
      DXGI_FORMAT resource, dsv, copy, srv;
    };
    constexpr Format formats[] = {
        {DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
        {DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
        {DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS},
        {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS},
        {DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS},
        {DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT}};
    pool = std::make_shared<scene::DepthPool>();
    for (const auto& format : formats) {
      auto shape = desc;
      shape.Format = format.resource;
      const bool borrowable = shape.Format != format.dsv;
      Check(scene::BorrowableDepth(shape, 8, 8) == borrowable, "only a typeless depth allocation is directly readable");
      auto denied = shape;
      denied.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
      Check(!scene::BorrowableDepth(denied, 8, 8), "the private copy cannot be replaced with a denied SRV");
      depth.Reset();
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape,
                D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&depth))), "format-specific depth allocation");
      auto typed = view;
      typed.Format = format.dsv;
      gpu.device->CreateDepthStencilView(depth.Get(), &typed, dsv);
      ++frame.application_attempt;
      ++frame.source_sequence;
      auto result = observe(Case::FORMAT);
      auto* resolved = result.Resolve(gpu.queue.Get(), color.Get(), configuration, frame);
      Check(resolved && resolved != depth.Get() && resolved->GetDesc().Format == format.copy,
            "the observed producer delivered its private texture in the expected family");
      PlaneProbe::ReadTile(result.read, format.srv);
      probe.Load(resolved, format.srv);
      namespace game = runtime::native_fg_input;
      // The same DSV can arrive as a game SDK tag without an observer.
      // Borrow readable through-Present tags. Shorter leases and DSV-only
      // formats need a shader-readable copy while the producer is recording.
      for (const bool through_present : {true, false}) {
        auto tag = game::Capture(game::Role::DEPTH, depth.Get(), state, 0, 0, 8, 8, through_present, gpu.list.Get());
        const bool direct = through_present && borrowable;
        Check(tag.texture && (tag.texture.Get() == depth.Get()) == direct && static_cast<bool>(tag.snapshot) != direct,
              "the game SDK keeps readable depth and snapshots only when needed");
        probe.Load(tag.texture.Get(), format.srv);
      }
      const std::weak_ptr<queue::GuideReadPacket> lease = result.read.packet;
      result = {};
      reset();
      Check(SUCCEEDED(producer->Close()) && lease.expired(), "release the packet before replacing its DSV");
    }
    std::cout << "PASS WARP+MOCK D3D12 D16 D24 D32S8 D32 depth plane SRV loads and content readback, through-Present and short-lived SDK tags\n";
  }
  if (!had_copy_hooks && !had_source_hooks) {
    runtime::UnhookMixedPresentCopyHooks();
    Check(!runtime::RendererWritesCovered(producer.Get()), "detach the fixture's copy hooks");
  } else if (!had_source_hooks) {
    runtime::UnhookPresentSourceHooks();
  }
  Check(had_source_hooks || !runtime::PresentSourceUnpredicated(producer.Get()),
        "uninstalling native source hooks invalidates old predication evidence");
  std::cout << "PASS WARP+MOCK D3D12 scene depth whole color copies, partial and overwrite rejection, recording retirement\n";
}

}  // namespace scene_depth_dx12_cases
