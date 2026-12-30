/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3dcompiler.h>
#include <thread>

// Included by the ordinary Present fixture after the model and host adapters.
namespace ordinary_depth_dx12_cases {

namespace fixture = nr_edit_reuse_present_cases;
namespace addon = renodx::addons::dlss5;
namespace backend = addon::temporal_backend;
namespace camera = backend::standalone_camera_source;
namespace scene = addon::scene_feed;
using Microsoft::WRL::ComPtr;
using d3d12_test::Check;

struct Immediate final : nr::test::vk::CommandListApiStubs {
  fixture::Swapchain& owner;
  ID3D12GraphicsCommandList* list;

  Immediate(fixture::Swapchain& output, ID3D12GraphicsCommandList* commands) : owner(output), list(commands) {}
  uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(list); }
  reshade::api::device* get_device() override { return &owner.device; }
};

// A physical game list distinct from the ReShade immediate list. Only the
// ReShade metadata callbacks are represented by direct observer calls. Clear,
// draw, transitions, Close, Execute and the reader use their native hooks.
struct Geometry {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Resource> depth;
  ComPtr<ID3D12DescriptorHeap> dsv_heap, rtv_heap;
  ComPtr<ID3D12RootSignature> signature;
  ComPtr<ID3D12PipelineState> pipeline;
  bool first = true, split = false;
  bool packed;
  UINT size;

  Geometry(Gpu& gpu, UINT extent, bool stencil = false) : packed(stencil), size(extent) {
    auto* device = gpu.device.Get();
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = size, .Height = size, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = packed ? DXGI_FORMAT_R32G8X24_TYPELESS : DXGI_FORMAT_R32_TYPELESS,
        .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
    const D3D12_DESCRIPTOR_HEAP_DESC dsv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1};
    const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
    Check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
              D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&depth)))
          && SUCCEEDED(device->CreateDescriptorHeap(&dsv, IID_PPV_ARGS(&dsv_heap)))
          && SUCCEEDED(device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&rtv_heap))), "ordinary DSV and RTV heaps");
    const D3D12_DEPTH_STENCIL_VIEW_DESC view{.Format = packed ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D32_FLOAT,
                                            .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
    device->CreateDepthStencilView(depth.Get(), &view, dsv_heap->GetCPUDescriptorHandleForHeapStart());

    constexpr char source[] = R"(
      cbuffer Draw : register(b0) { uint phase; };
      float4 VS(uint vertex : SV_VertexID) : SV_Position {
        return float4(vertex == 1 ? 3.0 : -1.0, vertex == 2 ? 3.0 : -1.0, 0, 1);
      }
      float4 PS(float4 p : SV_Position, out float z : SV_Depth) : SV_Target {
        z = phase == 2 ? .375 : (((uint(p.x) + uint(p.y) + phase) & 1) ? .5 : .25);
        return float4(.25, .375, .5, .625);
      }
    )";
    ComPtr<ID3DBlob> vs, ps, serialized;
    const D3D12_ROOT_PARAMETER parameter{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
        .Constants = {0, 0, 1}, .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL};
    const D3D12_ROOT_SIGNATURE_DESC layout{.NumParameters = 1, .pParameters = &parameter};
    Check(SUCCEEDED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "VS", "vs_5_0", 0, 0, &vs, nullptr))
          && SUCCEEDED(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "PS", "ps_5_0", 0, 0, &ps, nullptr))
          && SUCCEEDED(D3D12SerializeRootSignature(&layout, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr))
          && SUCCEEDED(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                IID_PPV_ARGS(&signature))), "ordinary geometry shaders");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = signature.Get();
    pso.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    pso.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    pso.SampleMask = UINT_MAX;
    pso.BlendState.RenderTarget[0] = {FALSE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
        D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD, D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.DepthStencilState.DepthEnable = TRUE;
    pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = fixture::FORMAT;
    pso.DSVFormat = view.Format;
    pso.SampleDesc.Count = 1;
    Check(SUCCEEDED(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)))
          && SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
          && SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)))
          && SUCCEEDED(list->Close()), "ordinary geometry command list");
    if (packed) {
      // The auxiliary render target does not change the first depth plane.
      pso.NumRenderTargets = 2;
      for (const auto format : {DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D16_UNORM}) {
        pso.RTVFormats[1] = format == DXGI_FORMAT_D24_UNORM_S8_UINT ? DXGI_FORMAT_R16G16B16A16_SNORM
                                                                  : DXGI_FORMAT_R16G16_FLOAT;
        pso.DSVFormat = format;
        ComPtr<ID3D12PipelineState> mrt;
        Check(SUCCEEDED(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&mrt))), "ordinary MRT pipeline");
        camera::mrt::Register(mrt.Get(), pso);
        const auto binding = camera::mrt::Binding(mrt.Get());
        Check(binding && binding->reversed && binding->color == fixture::FORMAT && binding->auxiliary == pso.RTVFormats[1],
              "MRT preserves the color pair and Z convention for float and UNORM depth views");
      }
    }
  }

  void Submit(Gpu& gpu, ID3D12Resource* color, UINT phase,
              const std::function<void(ID3D12GraphicsCommandList*)>& tag = {}) {
    const auto id = reinterpret_cast<uintptr_t>(list.Get());
    const auto resource = reinterpret_cast<uintptr_t>(depth.Get());
    const auto dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
    const auto rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    gpu.device->CreateRenderTargetView(color, nullptr, rtv);
    const D3D12_VIEWPORT viewport{0.f, 0.f, static_cast<float>(size), static_cast<float>(size), 0.f, 1.f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(size), static_cast<LONG>(size)};
    const auto resting = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    auto& observer = camera::observer;
    const bool active = observer.Enabled();
    if (active) {
      const auto source = camera::internal::NativeQueueIdentity(gpu.queue.Get());
      observer.AddList(id, id, source.device, camera::internal::ListKind::D12_DIRECT);
    }
    Check(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), pipeline.Get())), "ordinary game list reset");
    if (active) observer.ResetList(id);
    list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
    Check(native::PresentSourceUnpredicated(list.Get()), "native list is unpredicated");
    const auto change = [&](bool writing) {
      D3D12_RESOURCE_BARRIER planes[2]{};
      planes[0].Transition = {depth.Get(), packed ? 0u : D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                              D3D12_RESOURCE_STATE_DEPTH_WRITE, resting};
      planes[1].Transition = {depth.Get(), 1, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE};
      if (writing) {
        for (auto& plane : planes) std::swap(plane.Transition.StateBefore, plane.Transition.StateAfter);
      }
      list->ResourceBarrier(packed ? 2 : 1, planes);
    };
    if (!first) change(true);
    first = false;
    native::Transition(list.Get(), color, fixture::PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->SetGraphicsRootSignature(signature.Get());
    list->SetGraphicsRoot32BitConstant(0, phase, 0);
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (active) observer.DepthClearView(id, resource, dsv.ptr);
    const auto flags = packed ? D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL : D3D12_CLEAR_FLAG_DEPTH;
    list->ClearDepthStencilView(dsv, flags, 0.f, 0x17, 0, nullptr);
    if (active) {
      observer.DepthPipeline(id, true);
      observer.DepthScissor(id, size, size);
      observer.DepthTargets(id, resource, dsv.ptr, reinterpret_cast<uintptr_t>(color), size, size);
      observer.BindViewport(id, {.width = viewport.Width, .height = viewport.Height});
      observer.BindDepth(id, dsv.ptr, resource, camera::internal::HoldDepth(resource));
      observer.DrawGeometry(id);
    }
    const uint32_t draws = split ? ::scene_feed::live_policy::kMinSceneDraws : 1u;
    for (uint32_t i = 0; i < draws; ++i) list->DrawInstanced(3, 1, 0, 0);
    if (packed) {
      const D3D12_RECT right{static_cast<LONG>(size / 2), 0, static_cast<LONG>(size), static_cast<LONG>(size)};
      list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_STENCIL, 0.f, 0xe3, 1, &right);
    }
    if (split) {
      if (active) observer.CloseList(id);
      Check(SUCCEEDED(list->Close()), "close the geometry pass before the depth transition");
      ID3D12CommandList* geometry[]{list.Get()};
      gpu.queue->ExecuteCommandLists(1, geometry);
      // Reuse the command list, not the allocator storage of the first pass.
      Check(SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "record depth transition on a second recording");
      if (active) observer.ResetList(id);
    }
    change(false);
    native::Transition(list.Get(), color, D3D12_RESOURCE_STATE_RENDER_TARGET, fixture::PRESENT);
    if (tag) tag(list.Get());
    if (active) observer.CloseList(id);
    Check(SUCCEEDED(list->Close()), "ordinary game producer close");
    ID3D12CommandList* batch[]{list.Get()};
    gpu.queue->ExecuteCommandLists(1, batch);
  }
};

// Exercise the address and thread predicate in isolation. Only the physical
// swap below goes through the real DXGI return address in the queue hook.
inline void CheckSystemPresentOrder(Gpu& gpu, ID3D12CommandList* game) {
  native::StandaloneCameraQueueOrder order(gpu.queue.Get());
  auto* host = gpu.list.Get();
  order.host_immediate_commands = host;
  const auto* dxgi = order.dxgi.lpBaseOfDll;
  const auto* other = &order;
  Check(dxgi && order.IsSystemDxgi(dxgi) && !order.IsSystemDxgi(other), "system DXGI address range");
  const auto begin = [&] {
    order.ordinary_present_thread = GetCurrentThreadId();
    order.host_flush_seen = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    order.watch_thread = order.ordinary_present_thread;
    order.submit = order.turn_end = {};
#endif
  };
  begin();
  Check(!order.TakeSystemPresent(other, host) && order.TakeSystemPresent(dxgi, game)
            && !order.TakeSystemPresent(dxgi, game), "one identified host flush preserves one DXGI turn");
  begin();
  for (unsigned i = 0; i < 3; ++i) {
    Check(!order.TakeSystemPresent(other, host) && order.ordinary_present_thread == GetCurrentThreadId(),
          "each registered host flush remains an ordinary submission");
  }
  Check(order.TakeSystemPresent(dxgi, game) && !order.TakeSystemPresent(dxgi, game),
        "consecutive host flushes preserve exactly one system turn");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(order.turn_end.call == 4 && order.turn_end.dxgi && !order.turn_end.host && order.turn_end.pending
            && order.turn_end.same_thread && order.turn_end.single && !order.submit.pending,
        "the DXGI call consumes the turn after the last host flush");
#endif
  begin();
  Check(!order.TakeSystemPresent(other, host) && !order.TakeSystemPresent(other, game)
            && !order.TakeSystemPresent(other, host) && !order.TakeSystemPresent(dxgi, game),
        "another host flush cannot restore the turn consumed by application work");
  begin();
  Check(!order.TakeSystemPresent(dxgi, nullptr) && !order.TakeSystemPresent(dxgi, game),
        "an ambiguous or failed forward consumes the turn");
  begin();
  bool granted = false;
  std::thread different([&] { granted = order.TakeSystemPresent(dxgi, game); });
  different.join();
  Check(!granted && !order.TakeSystemPresent(dxgi, game), "another thread cannot inherit the system turn");
#if defined(NR_NEXUS_DEV_CONTROL)
  Check(order.turn_end.call == 1 && order.turn_end.dxgi && !order.turn_end.same_thread
            && order.submit.same_thread && !order.submit.pending, "retain caller thread attribution after the turn ends");
#endif
  begin();
  std::thread foreign_host([&] { order.TakeSystemPresent(other, host); });
  foreign_host.join();
  Check(!order.TakeSystemPresent(dxgi, game), "a host flush on another thread cannot extend the turn");
}

// The companion and the NR model are the only substituted processing stages.
// The independent companion WARP case covers R32 -> R16 normalization. Here
// the companion must actually read the current snapshot on the submitted GPU
// list; matching R16 guide images are deterministic fixture data.
struct Companion {
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* plane = nullptr;
  ID3D12Resource* normalized = nullptr;
  d3d12_test::TextureTransfer* readback = nullptr;
  DXGI_FORMAT expected = DXGI_FORMAT_R32_TYPELESS;
  backend::FrameDx12 input{};
  UINT observed = 0, flow_attempts = 0;
  bool warming = false;

  backend::Result Record(const backend::FrameDx12& frame, backend::OutputDx12& output) noexcept {
    if (frame.native_depth) {
      ++observed;
      input = frame;
      const auto desc = frame.native_depth->GetDesc();
      if (!frame.commands || desc.Format != expected
          || desc.Width != frame.visible_width || desc.Height != frame.visible_height) return backend::Result::INVALID_INPUT;
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = frame.native_depth, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = readback->readback.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = readback->footprint};
      // This fixture reads back the sampled plane for comparison only. The
      // borrowed D32S8 keeps stencil in the game's separate COPY_SOURCE state.
      const auto before = (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
          ? D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : NATIVE_INPUT_STATE;
      D3D12_RESOURCE_BARRIER read{};
      read.Transition = {frame.native_depth, 0, before, D3D12_RESOURCE_STATE_COPY_SOURCE};
      frame.commands->ResourceBarrier(1, &read);
      frame.commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      std::swap(read.Transition.StateBefore, read.Transition.StateAfter);
      frame.commands->ResourceBarrier(1, &read);
    }
    const bool pending = frame.native_depth && warming;
    output = {.result = pending ? backend::Result::WARMING : backend::Result::READY,
              .motion = pending ? nullptr : motion, .depth = frame.native_depth ? normalized : plane,
              .source_generation = frame.source_generation, .source_sequence = frame.source_sequence,
              .width = frame.visible_width, .height = frame.visible_height, .motion_ready = !pending, .depth_ready = true};
    return output.result;
  }
};

inline void Run(Gpu& gpu, fixture::Swapchain& output, UINT size, const auto& back, const auto& finish,
                const auto& submit, const auto& swap, const auto& event, const auto& read_back, const auto& upload) {
  D3D12_RESOURCE_DESC shape{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Width = size, .Height = size, .DepthOrArraySize = 1, .MipLevels = 1,
      .Format = DXGI_FORMAT_R32G8X24_TYPELESS, .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
  Check(scene::dx12::BorrowableDepth(shape, size, size), "typeless D32S8 supports a depth SRV");
  shape.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
  Check(!scene::dx12::BorrowableDepth(shape, size, size), "a denied SRV stays on the copy path");
  shape.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
  shape.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  Check(!scene::dx12::BorrowableDepth(shape, size, size), "a typed DSV stays on the copy path");
  Check(native::NeedsPresentNrGroup() && !native::EffectiveIndependentFgEnabled()
            && native::queue_tracking_active.load() && scene::Enabled() && native::TemporalGuideEstimationEnabled(),
        "ordinary NR demand, queue tracking and scene discovery");
  Immediate immediate(output, gpu.list.Get());
  Geometry geometry(gpu, size);
  CheckSystemPresentOrder(gpu, geometry.list.Get());
  bool host_flushed = false;
  auto motion = gpu.Texture(size, size, DXGI_FORMAT_R16G16_FLOAT, NATIVE_INPUT_STATE);
  auto plane = gpu.Texture(size, size, DXGI_FORMAT_R16_FLOAT, NATIVE_INPUT_STATE);
  const std::array normalized{
      gpu.Texture(size, size, DXGI_FORMAT_R16_FLOAT, NATIVE_INPUT_STATE),
      gpu.Texture(size, size, DXGI_FORMAT_R16_FLOAT, NATIVE_INPUT_STATE)};
  auto tag_motion = gpu.Texture(size + 4, size + 4, DXGI_FORMAT_R16G16_FLOAT, NATIVE_INPUT_STATE);
  auto tag_depth = gpu.Texture(size, size, DXGI_FORMAT_R32_FLOAT, NATIVE_INPUT_STATE);
  upload(tag_motion.Get(), std::vector<uint32_t>((size + 4) * (size + 4), 0), NATIVE_INPUT_STATE);
  upload(tag_depth.Get(), std::vector<float>(size * size, .625f), NATIVE_INPUT_STATE);
  auto raw_shape = gpu.Texture(size, size, DXGI_FORMAT_R32_TYPELESS);
  auto readback = gpu.CreateTextureTransfer(raw_shape.Get());
  upload(motion.Get(), std::vector<uint32_t>(size * size, 0), NATIVE_INPUT_STATE);
  upload(plane.Get(), std::vector<uint16_t>(size * size, 0x3800), NATIVE_INPUT_STATE);
  for (UINT phase = 0; phase < normalized.size(); ++phase) {
    std::vector<uint16_t> pixels(size * size);
    for (UINT i = 0; i < pixels.size(); ++i) pixels[i] = (i / size + i % size + phase) & 1 ? 0x3800 : 0x3400;
    upload(normalized[phase].Get(), pixels, NATIVE_INPUT_STATE);
  }
  submit();

  static Companion probe;
  probe = {.motion = motion.Get(), .plane = plane.Get(), .readback = &readback};
  auto companion = std::make_shared<backend::client::Module>();
  companion->create = +[](const backend::CreateDx12*, void** handle) noexcept {
    *handle = &probe;
    return backend::Result::READY;
  };
  companion->record_shared_guides = +[](void*, const backend::FrameDx12* frame, backend::AmdFlowRefinement,
      backend::OutputDx12* guides, backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12*,
      backend::StandaloneDepthPrefixDx12*, backend::DepthPolicy) noexcept {
    *origin = frame->native_motion ? backend::MotionSourceDx12::NATIVE : backend::MotionSourceDx12::AMD_ESTIMATED;
    return probe.Record(*frame, *guides);
  };
  companion->record = +[](void*, const backend::FrameDx12*, backend::OutputDx12*) noexcept {
    return backend::Result::UNSUPPORTED;
  };
  companion->stage_nvof_tuned = +[](void*, const backend::StageNvofDx12*, const backend::NvofTuningDx12*,
                                     backend::NvofOutcomeDx12* result, backend::NvofSettingsReceiptDx12*) noexcept {
    ++probe.flow_attempts;
    result->result = backend::Result::UNSUPPORTED;
    return result->result;
  };
  companion->discard_nvof = +[](void*, const backend::FrameDx12*) noexcept {};
  companion->commit = +[](void*, const backend::SubmittedDx12*) noexcept {};
  companion->destroy = +[](void*) noexcept {};
  std::shared_ptr<backend::client::Module> previous;
  {
    const std::unique_lock lock(backend::client::modules.mutex);
    previous = std::exchange(backend::client::modules.current, companion);
  }
  const auto key = reinterpret_cast<uintptr_t>(&output);
  ID3D12Resource* bound_depth = nullptr;
  ID3D12Resource* bound_motion = nullptr;
  const auto cleanup = [&] {
    model_parameter_observer = {};
    addon::sr::enabled = false;
    scene::SetEnabled(true);
    output.queue.immediate = nullptr;
    {
      const std::unique_lock lock(backend::client::modules.mutex);
      backend::client::modules.current = previous;
    }
    camera::observer.RemoveList(reinterpret_cast<uintptr_t>(geometry.list.Get()));
    bool released = false;
    {
      addon::RuntimeLock lock(native::runtime_mutex);
      native::RetirePresentStream(&output);
      native::ordinary_sl_guides::Clear();
      released = native::ReleasePresentPath();
    }
    addon::output_framerate::DestroyPresentOutput(key);
    native::DrainRetiredResources(true);
    native::UnhookMixedPresentCopyHooks();
    native::UnhookCommandListStateHooks();
    native::UnhookQueueCompletionHooks();
    probe = {};
    return released;
  };
  struct Session {
    const decltype(cleanup)& release;
    bool active = true;
    ~Session() {
      if (!active) return;
      try {
        if (!release()) std::cerr << "ordinary DX12 release incomplete after failure\n";
      } catch (...) {
        std::cerr << "ordinary DX12 teardown threw after failure\n";
      }
    }
  } session{cleanup};

  output.queue.immediate = &immediate;
  Check(native::InstallCommandListStateHooks(geometry.list.Get())
            && native::InstallMixedPresentCopyHooks(geometry.list.Get())
            && native::InstallPresentSourceHooks(geometry.list.Get())
            && native::RendererWritesCovered(geometry.list.Get()), "ordinary geometry hooks");
  addon::output_framerate::RegisterPresentOutput(key,
      reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(gpu.device.Get())),
      reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(output.swapchain.Get())),
      output.BackbufferIdentities());
  funnel_accounting_tests::Restore hooks;
  hooks.Value(&native::real_streamline_set_tag_for_frame);
  hooks.Value(&native::real_streamline_set_constants);
  native::real_streamline_set_tag_for_frame = +[](const sl::FrameToken&, const sl::ViewportHandle&,
      const sl::ResourceTag*, uint32_t, sl::CommandBuffer*) { return sl::Result::eOk; };
  native::real_streamline_set_constants = +[](const sl::Constants&, const sl::FrameToken&, const sl::ViewportHandle&) {
    return sl::Result::eOk;
  };
  bool correct_view = false;
  int bound_inverted = -1;
  float bound_scale = 0.f;
  model_parameter_observer = [&](const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter* block) {
    bound_depth = native::GetD3D12Resource(block, "DLSSNR.Depth");
    bound_motion = native::GetD3D12Resource(block, "DLSSNR.MVec");
    bound_inverted = native::GetInt(block, "DLSSNR.DepthInverted", -1);
    bound_scale = native::GetFloat(block, "DLSSNR.MVecScaleX");
    correct_view = native::GetUInt(block, "DLSSNR.MVecSubrectBaseX", 0) == 2
        && native::GetUInt(block, "DLSSNR.MVecSubrectBaseY", 0) == 1
        && native::GetUInt(block, "DLSSNR.MVecSubrectWidth", 0) == size
        && native::GetUInt(block, "DLSSNR.DepthSubrectWidth", 0) == size;
  };
  unsigned frame = 0, nr_writes = 0, receipts = 0;
  enum class Mode { WARM, READY, FLAT, OFF, SR, UNTRACKED };
  enum class Tags { NONE, MOTION, NO_CONSTANTS, PAIR };
  const auto present = [&](Mode mode, Tags tags = Tags::NONE) {
    const bool sr = mode == Mode::SR;
    const auto phase = mode == Mode::FLAT ? 2u : frame & 1u;
    ++frame;
    auto* color = back();
    bound_motion = bound_depth = nullptr;
    probe.normalized = normalized[phase & 1].Get();
    probe.warming = mode == Mode::WARM;
    probe.input = {};
    probe.observed = probe.flow_attempts = 0;
    const auto prior_calls = model_calls;
    const auto observed_queue = camera::SourceIdentity(&output.queue);
    const auto last = native::present_streams.find(&output);
    const auto token = last != native::present_streams.end() ? last->second.standalone_camera_token : 0;
    const auto tag_begin = last != native::present_streams.end() ? last->second.application_time_ns : 0;
    const bool constants_known = tags != Tags::NO_CONSTANTS;
    const bool tagged = tags != Tags::NONE && !native::PreferEstimatedMotion();
    constexpr uint32_t viewport = 201;
    geometry.Submit(gpu, color, phase, [&](ID3D12GraphicsCommandList* list) {
      if (tags == Tags::NONE) return;
      const sl::ViewportHandle view(viewport);
      const fixture::OutputFrameToken token(frame);
      sl::Constants constants;
      constants.motionVectors3D = sl::eFalse;
      constants.cameraMotionIncluded = sl::eTrue;
      constants.motionVectorsJittered = sl::eTrue;
      constants.depthInverted = sl::eFalse;
      constants.reset = sl::eFalse;
      constants.mvecScale = {.5f, -.25f};
      constants.jitterOffset = {.25f, -.25f};
      sl::Resource vectors(sl::ResourceType::eTex2d, tag_motion.Get()), depth(sl::ResourceType::eTex2d, tag_depth.Get());
      vectors.state = depth.state = NATIVE_INPUT_STATE;
      const sl::Extent mv_rect{.top = 1, .left = 2, .width = size, .height = size};
      const sl::Extent depth_rect{.width = size, .height = size};
      const sl::ResourceTag resources[]{
          {&vectors, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &mv_rect},
          {&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &depth_rect}};
      Check((!constants_known || native::HookedStreamlineSetConstants(constants, token, view) == sl::Result::eOk)
                && native::HookedStreamlineSetTagForFrame(token, view, resources, tags == Tags::PAIR ? 2 : 1, list)
                    == sl::Result::eOk, "ordinary tag-only application turn");
    });
    ComPtr<ID3D12GraphicsCommandList> untracked;
    if (mode == Mode::UNTRACKED) {
      // A second, unknown application recording must still revoke this D.
      // Only the private NR lists are exempt from camera observation.
      Check(camera::observer.DepthArmed() && SUCCEEDED(gpu.device->CreateCommandList(
                0, D3D12_COMMAND_LIST_TYPE_DIRECT, geometry.allocator.Get(), nullptr, IID_PPV_ARGS(&untracked)))
                && SUCCEEDED(untracked->Close())
                && !camera::observer.HasList(reinterpret_cast<uintptr_t>(untracked.Get()))
                && !backend::IsCameraNeutralCommandsDx12(untracked.Get()), "untracked application recording");
      ID3D12CommandList* extra[]{untracked.Get()};
      gpu.queue->ExecuteCommandLists(1, extra);
    }
    finish();
    // Prove the original submission before NR adds a second recording that
    // uses the same image. Keep the snapshot to verify both consumers below.
    const auto tag_end = tagged ? native::SteadyNowNs() : 0;
    const auto tagged_fields = [&]() -> std::optional<native::ordinary_sl_guides::Receipt> {
      if (!tagged) return {};
      const addon::RuntimeLock lock(native::runtime_mutex);
      const auto owner = addon::output_framerate::MatchPresentOutput(key,
          reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color)));
      return native::ordinary_sl_guides::ReadApplicationTags(owner, gpu.queue.Get(), tag_begin, tag_end);
    }();
    if (tagged) {
      Check(tagged_fields && tagged_fields->key.viewport == viewport && tagged_fields->key.frame == frame
                && tagged_fields->motion.snapshot && tagged_fields->motion.texture.Get() != tag_motion.Get()
                && !!tagged_fields->depth.texture == (tags == Tags::PAIR), "current application owns this exact private tag");
      if (tags == Tags::PAIR) {
        namespace protocol = addon::fg::input;
        const addon::RuntimeLock lock(native::runtime_mutex);
        auto receiver = std::make_unique<native::PresentStream>();
        receiver->application_output = addon::output_framerate::MatchPresentOutput(key,
            reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color)));
        receiver->standalone_source_begin_ns = tag_begin;
        receiver->application_time_ns = tag_end;
        receiver->temporal_frontend = output.get_native();
        receiver->temporal_fg_owner = true;
        auto& route = protocol::route;
        const auto previous_request = route.Requested();
        route.Configure(protocol::Source::DLSS_G);
        route.Attach(receiver->temporal_frontend);
        const auto lease = route.Begin(protocol::Source::DLSS_G, viewport);
        route.Complete(lease, true, true);
        auto& batch = native::native_fg_input::batch;
        auto& packet = batch.For(lease, frame + 1);
        packet.backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color));
        const auto has_depth = [&] { return native::HasApplicationDepth12(*receiver, color, gpu.queue.Get()); };
        Check(lease && !has_depth() && batch.Peek(lease, packet.backbuffer).frame == &packet,
              "another DLSS-G token cannot suppress discovery or consume the game packet");
        receiver->temporal_fg_owner = false;
        Check(has_depth(), "the ordinary reader keeps the current SL depth independently of any game token");
        receiver->temporal_fg_owner = true;
        packet.token = frame;
        auto other = lease;
        ++other.context;
        Check(has_depth() && !native::MatchesGameTags12(*tagged_fields, other, frame),
              "the matching game token and viewport can supply D");
        batch = {};
        route.Configure(previous_request);
      }
    }
    const auto recorded_views = camera::observer.ObservedViews(observed_queue, token);
    const bool matching_view = recorded_views.size() == 1 && recorded_views.front().depth_owner.get() == geometry.depth.Get();
    const bool registered = camera::observer.HasList(reinterpret_cast<uintptr_t>(geometry.list.Get()));
    if (sr) {
      // WARP cannot authorize DLAA/NGX. Exercise the actual ordinary SR-only
      // selection and the exact reader offered to that stage, then stop there.
      const auto attempt = native::BeginOrdinaryPresentAttempt(&output.queue, &output);
      Check(static_cast<bool>(attempt), "ordinary SR attempt before effects");
      native::ObserveTemporalApplication(&output.queue, &output);
    } else {
      event();
    }
    const auto& stream = native::present_streams.at(&output);
    const auto& proof = stream.standalone_depth12;
    const auto& delivery = stream.temporal_nr_guides;
    const auto& source = stream.standalone_source;
    const bool used = stream.ordinary_depth_delivered;
    const auto diag = camera::observer.Diagnostics(observed_queue);
    const auto seq = stream.temporal_source.pair.current.source.sequence;
    const auto& selected = stream.standalone_camera_frames[seq % stream.standalone_camera_frames.size()];
    std::array<uintptr_t, 2 * DXGI_MAX_SWAP_CHAIN_BUFFERS> inventory;
    const auto count = addon::output_framerate::CopyPresentBufferIdentities(
        stream.application_output, stream.standalone_source.application_color, inventory);
    std::cout << "ordinary_scene_depth frame=" << frame << " mode=" << static_cast<int>(mode)
              << " sequence=" << stream.application_sequence << " continuous=" << stream.temporal_source.pair.continuous
              << " owner=" << !!stream.ordinary_depth_owner << " armed=" << !!stream.standalone_depth_request
              << " watched=" << !!token << " registered=" << registered << " views=" << recorded_views.size()
              << " same_d=" << matching_view << " seal=" << static_cast<unsigned>(diag.status)
              << " surfaces=" << diag.summary_surfaces << " matched=" << diag.matching_views << " draws=" << diag.draw_states
              << " selected=" << (selected && selected->frame.sequence == seq)
              << " complete=" << source.complete_scene << " inventory=" << count << " hooks=" << stream.standalone_depth_hooks
              << " confirmed=" << !!proof << " borrowed=" << !!proof.borrowed << " sampled=" << probe.observed
              << " attributed=" << delivery.discovered_depth << " delivered=" << used
              << " nr=" << model_calls - prior_calls << " pause=" << static_cast<int>(stream.ordinary_depth_pause)
              << std::endl;
    Check(!stream.temporal_fg_owner && !stream.temporal_provider_consumer && stream.real_guides == (!sr && tagged),
          "ordinary Present distinguishes accepted tags from FG ownership");
    if (tagged) {
      Check(tag_begin == stream.standalone_source_begin_ns && tag_end <= stream.application_time_ns,
            "the private tag was accepted in the current application interval");
      if (!sr) {
        const auto status = scene::Read(stream.application_output);
        const auto& nr = status.consumers[static_cast<size_t>(scene::Consumer::NR)];
        std::cout << "ordinary_scene_sl frame=" << frame << " constants=" << constants_known
                  << " native_m=" << (bound_motion == tagged_fields->motion.texture.Get())
                  << " view=" << correct_view << " scale=" << bound_scale << " inverted=" << bound_inverted
                  << " guide_m=" << (probe.input.native_motion == bound_motion)
                  << " read=" << tagged_fields->motion.snapshot->read.value << " fence=" << delivery.value
                  << " flow=" << probe.flow_attempts << " sources=" << static_cast<unsigned>(nr.motion)
                  << '/' << static_cast<unsigned>(nr.depth) << std::endl;
        Check(nr.sequence == stream.application_sequence && nr.motion == scene::Source::GAME
                  && bound_motion == tagged_fields->motion.texture.Get() && correct_view && !probe.flow_attempts
                  && bound_scale == (constants_known ? .5f * size : 1.f),
              "native M reaches NR unchanged without requesting another flow");
        if (tags == Tags::PAIR) {
          Check(nr.depth == scene::Source::GAME && bound_depth == tagged_fields->depth.texture.Get()
                    && !bound_inverted && !proof.read && !probe.observed && !used,
                "the game's own forward depth supersedes the observed reverse-Z D");
        } else {
          const auto& read = tagged_fields->motion.snapshot->read;
          Check(nr.depth == scene::Source::DISCOVERED && bound_inverted == 1 && used
                    && read && read.fence == delivery.fence && read.value == delivery.value
                    && delivery.motion_source == backend::MotionSourceDx12::NATIVE
                    && delivery.native_motion_source == tagged_fields->motion.identity
                    && !delivery.HasNativePair(source.source_epoch, source.source_sequence)
                    && probe.input.native_motion == bound_motion
                    && probe.input.motion_view_offset_x == 2.f / (size + 4) && probe.input.motion_view_offset_y == 1.f / (size + 4)
                    && probe.input.motion_view_scale_x == static_cast<float>(size) / (size + 4)
                    && probe.input.motion_to_uv_x == (constants_known ? .5f : 1.f / size)
                    && probe.input.motion_to_uv_y == (constants_known ? -.25f : 1.f / size)
                    && probe.input.motion_includes_jitter == constants_known && probe.input.native_jitter_known == constants_known
                    && (!constants_known || (probe.input.native_jitter_u == .25f / size && probe.input.native_jitter_v == -.25f / size)),
                "the depth producer reads the same SL motion view and phase without claiming a game pair");
        }
      }
    }
    bool sr_offer = false;
    if (sr) {
      Check(!native::NeedsPresentNrGroup() && native::EffectiveNativeDlaaEnabled()
                && stream.present_sr == native::PresentSrChoice::DLAA && model_calls == prior_calls
                && !stream.dlaa.written && !used, "ordinary SR selection does not invent an NGX receipt");
      if (proof.read) {
        const auto& owner = native::ordinary_present_attempts.at(&output);
        backend::FrameDx12 offered{.color = color, .source_generation = source.source_epoch,
            .source_sequence = source.source_sequence, .visible_width = size, .visible_height = size};
        if (tagged_fields) {
          native::BindApplicationTagsDx12(offered, *tagged_fields, false);
          Check(offered.native_motion == tagged_fields->motion.texture.Get() && !offered.native_depth,
                "the ordinary SR reader receives only this frame's tagged M");
        }
        sr_offer = native::ResolveOrdinaryDepth12(stream, owner, gpu.queue.Get(), offered) == proof.read.packet->depth.Get();
        Check(sr_offer && proof.read.packet->depth.Get() != geometry.depth.Get(), "SR-only ordinary receiver sees current private D");
        offered.native_depth = geometry.depth.Get();
        Check(!native::ResolveOrdinaryDepth12(stream, owner, gpu.queue.Get(), offered), "existing native depth wins");
      }
    }
    if (mode == Mode::UNTRACKED) {
      const auto observed = camera::observer.Diagnostics(camera::SourceIdentity(&output.queue));
      Check(observed.status == camera::CaptureStatus::INCOMPLETE && !stream.standalone_depth_request,
            "unknown application submission revokes both the current proof and the next watch");
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto& audit = stream.present_work.depth;
      Check(audit.last_unarmed_sequence == seq && audit.last_unarmed_epoch == stream.temporal_epoch
                && audit.status == static_cast<uint8_t>(camera::CaptureStatus::INCOMPLETE)
                && audit.native_lists.unmapped != 0 && audit.native_lists.first_failure
                && std::string_view(audit.native_lists.first_failure) == "unmapped",
            "unarmed diagnostic records the rejected frame without reviving its depth");
      const auto& missing = audit.native_lists.first_unmapped;
      Check(missing.call && missing.index == 1 && missing.count == 1 && missing.single && !missing.dxgi && !missing.host
                && missing.same_thread && audit.native_lists.turn_end.call < missing.call && !missing.pending,
            "the unmapped application list follows the system turn and carries its own submission site");
#endif
    }
    if (mode == Mode::OFF || mode == Mode::FLAT || mode == Mode::UNTRACKED) {
      Check(!proof.read && !probe.observed && !used && bound_depth != normalized[0].Get()
                && bound_depth != normalized[1].Get(), "a rejected application frame cannot reuse the previous scene D");
      if (mode == Mode::OFF) {
        Check(!stream.ordinary_depth_owner && !stream.standalone_camera_token && !stream.standalone_depth_request
                  && !camera::observer.DepthArmed(), "disabled discovery retires the ordinary observer");
      }
    }
    if (probe.observed) {
      ++receipts;
      Check(probe.observed == 1 && proof && source.complete_scene && probe.input.color == color
                && !!proof.borrowed == geometry.split && !!proof.read != geometry.split
                && probe.input.native_depth == proof.Input() && (probe.input.native_depth == geometry.depth.Get()) == geometry.split
                && probe.input.native_depth_inverted && !!probe.input.native_motion == tagged
                && probe.input.source_sequence == stream.application_sequence
                && probe.input.source_sequence == source.source_sequence && probe.input.source_generation == source.source_epoch
                && delivery.HasGuides(source.source_epoch, source.source_sequence) && delivery.native_depth
                && delivery.fence->GetCompletedValue() >= delivery.value, "same-frame independent guide read completes");
      const auto pixels = gpu.ReadTexture(readback);
      Check(pixels.size() == size * size * sizeof(float), "ordinary companion read covers all depth pixels");
      for (UINT i = 0; i < size * size; ++i) {
        float z;
        std::memcpy(&z, pixels.data() + i * sizeof(z), sizeof(z));
        Check(z == (((i / size + i % size + phase) & 1) ? .5f : .25f), "current alternating D was actually sampled");
      }
      if (mode == Mode::WARM) {
        Check(delivery.guides.result == backend::Result::WARMING && !delivery.guides.depth_ready
                  && !delivery.discovered_depth && delivery.depth_binding == backend::client::DepthBindingDx12::UNAVAILABLE
                  && !used && bound_depth != probe.normalized && bound_depth != geometry.depth.Get()
                  && bound_depth != probe.input.native_depth, "WARMING cannot leak a raw game depth binding");
      }
    }
    if (used) {
      Check(mode == Mode::READY && probe.observed && delivery.discovered_depth
                && delivery.guides.result == backend::Result::READY && delivery.guides.depth == probe.normalized
                && model_calls == prior_calls + 1 && bound_depth == probe.normalized
                && bound_motion == (tagged ? tagged_fields->motion.texture.Get() : motion.Get()),
            "NR model receives this normalized D and the selected M");
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto& audit = stream.present_work.depth;
      Check(audit.attempts >= audit.admitted && audit.admitted >= audit.active && audit.active >= audit.armed
                && audit.armed && audit.confirmed && scene::dx12::depth_diagnostics::forwarded.load(),
            "DEV counters distinguish ordinary admission, queued read and actual confirmation");
#endif
      // Read before DXGI rotates. This extra private command list cannot
      // participate in the next application's camera evidence.
      const native::InjectedCommandScope injected;
      const auto pixels = read_back();
      if (!pixels.empty()) {
        const auto& sample = pixels.at(pixels.size() / 2);
        std::cout << "ordinary_scene_depth RGBA16F=" << std::hex << sample[0] << ',' << sample[1]
                  << ',' << sample[2] << ',' << sample[3] << std::dec << '\n';
      }
      Check(pixels.size() == size * size && std::ranges::all_of(pixels, [](const auto& pixel) {
        return pixel[3] == fixture::GAME_PIXEL[3] && (pixel[0] != fixture::GAME_PIXEL[0]
            || pixel[1] != fixture::GAME_PIXEL[1] || pixel[2] != fixture::GAME_PIXEL[2]);
      }), "guided NR writes RGB and preserves alpha on the current DXGI buffer");
      Check(SUCCEEDED(gpu.list->Close()), "private readback returns to closed state");
      ++nr_writes;
    }
    if (!host_flushed && mode == Mode::WARM && stream.ordinary_depth_owner && stream.standalone_camera_token) {
      // Re-record and submit the same host list twice before the actual swap.
      // No injected scope masks these forwards from the native queue hook.
      const auto order = native::standalone_camera_queue_order.load();
      Check(order && order->host_immediate_commands.Get() == gpu.list.Get()
                && order->ordinary_present_thread == GetCurrentThreadId() && !order->host_flush_seen,
            "ordinary turn owns the host immediate list");
      for (unsigned i = 0; i < 2; ++i) {
        Check(SUCCEEDED(gpu.allocator->Reset()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
              "the registered immediate list can record a fresh flush");
        submit();
        Check(order->host_flush_seen && order->ordinary_present_thread == GetCurrentThreadId(),
              "each forwarded host immediate list preserves DXGI qualification");
      }
      host_flushed = true;
    }
    native::OnFinishPresent(&output.queue, &output);
    swap();
    return sr ? sr_offer : mode == Mode::WARM ? probe.observed != 0 : used;
  };

  const auto reach = [&](Mode mode, const char* reason) {
    for (unsigned i = 0; i < 72; ++i) {
      if (present(mode)) return;
    }
    Check(false, reason);
  };
  reach(Mode::WARM, "ordinary NR must offer a current private D during WARMING");
  Check(host_flushed, "ordinary WARMING included the host flush before DXGI");
  reach(Mode::READY, "ordinary NR must consume scene depth after warmup");
  Check(present(Mode::READY), "the next backbuffer must receive a distinct current receipt");
  {
    // A video transform owns its DXGI clock, not the application DSV watch.
    funnel_accounting_tests::Restore video;
    video.Atomic(&addon::sr::video::mode);
    video.Value(&companion->owns_frontend12);
    companion->owns_frontend12 = +[](const IDXGISwapChain4*) noexcept { return true; };
    addon::sr::video::mode = static_cast<uint32_t>(addon::sr::video::Mode::ENHANCE);
    const UINT attached = 1;
    const backend::ApplicationFrameIdentityDxgi id{735, 1309};
    ComPtr<IDXGISwapChain4> frontend;
    Check(SUCCEEDED(output.swapchain.As(&frontend))
              && SUCCEEDED(frontend->SetPrivateData(backend::VIDEO_OUTPUT_DXGI, sizeof(attached), &attached))
              && SUCCEEDED(frontend->SetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, sizeof(id), &id))
              && native::video::OwnsNr(), "video NR attached to the game output");
    auto* color = back();
    probe.normalized = normalized[frame & 1].Get();
    geometry.Submit(gpu, color, frame++ & 1u);
    finish();
    const auto attempt = native::BeginOrdinaryPresentAttempt(&output.queue, &output);
    native::ObserveTemporalApplication(&output.queue, &output);
    native::RecordStandaloneD3DSource(&output.queue, &output, native::StandaloneSourceTurn::EARLY_GUIDES);
    const auto& stream = native::present_streams.at(&output);
    Check(attempt && stream.ordinary_depth_owner && !stream.temporal_fg_owner && !stream.temporal_media_source.associated
              && stream.standalone_source.application_attempt == attempt.serial && attempt.serial != id.application_attempt
              && stream.standalone_guides.discovered_depth && !stream.ordinary_depth_delivered,
          "normalizing a game D for the transform is not a video consumer receipt");
    native::video::D3DGuides reader;
    backend::VideoFrameDx12 input{.application = frontend.Get(), .application_color = color,
        .queue = gpu.queue.Get(), .input = color, .buffer_generation = id.buffer_generation,
        .application_attempt = id.application_attempt - 1};
    Check(!reader.Acquire(input, false), "a different video attempt cannot take the current guides");
    ++input.application_attempt;
    const auto* fields = reader.Acquire(input, false);
    Check(fields && fields->SuppliedDepth() && fields->guides.depth == probe.normalized
              && native::StandaloneDepthSource(*fields) == scene::Source::DISCOVERED, "the video attempt reads current game D");
    const auto receipt = reader.Scene();
    const auto motion_source = native::StandaloneMotionSource(*fields);
    receipt.Record(nullptr, 0, scene::Consumer::NR, motion_source, scene::Source::DISCOVERED);
    Check(!stream.ordinary_depth_delivered, "a discarded video list does not renew D");
    {
      // The mock consumer actually reads the normalized plane on this queue.
      const native::InjectedCommandScope injected;
      Check(SUCCEEDED(gpu.allocator->Reset()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
            "open video reader list");
      auto* depth = fields->guides.depth;
      auto sampled = gpu.CreateTextureTransfer(depth);
      gpu.Transition(depth, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(depth, sampled);
      gpu.Transition(depth, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
      submit();
      Check(gpu.ReadTexture(sampled).size() == size * size * sizeof(uint16_t), "video read completed");
    }
    reader.Submitted(gpu.fence.Get(), gpu.serial);
    receipt.Record(gpu.fence.Get(), gpu.serial, scene::Consumer::NR, motion_source, scene::Source::DISCOVERED);
    Check(stream.ordinary_depth_delivered, "video consumption renews this ordinary watch");
    native::OnFinishPresent(&output.queue, &output);
    swap();
    frontend->SetPrivateData(backend::VIDEO_OUTPUT_DXGI, 0, nullptr);
    frontend->SetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, 0, nullptr);
  }
  funnel_accounting_tests::Restore settings;
  settings.Atomic(&native::independent_fg_enabled);
  native::independent_fg_enabled.store(1);
  Check(addon::fg::input::route.Automatic() && native::RequestedIndependentFgEnabled() && present(Mode::READY),
        "Auto requested without an attached FG writer still supplies the NR model with current scene depth");
  native::independent_fg_enabled.store(0);
  {
    funnel_accounting_tests::Restore flow;
    flow.Atomic(&native::motion_estimator);
    flow.Atomic(&native::nvof_analysis_size);
    flow.Atomic(&native::scene_motion_comparison);
    native::motion_estimator = 1;
    native::nvof_analysis_size = static_cast<uint32_t>(backend::NvofAnalysisSize::COMPATIBLE);
    Check(present(Mode::READY, Tags::MOTION) && present(Mode::READY, Tags::MOTION),
          "consecutive motion-only turns retain the same Direct depth watch");
    Check(present(Mode::READY, Tags::NO_CONSTANTS), "absent SL constants keep the tag's pixel units and unknown phase");
    Check(present(Mode::READY) && probe.flow_attempts == 1, "missing M requests optical flow again");
    native::scene_motion_comparison = 1;
    Check(present(Mode::READY, Tags::MOTION) && probe.flow_attempts == 1,
          "explicit comparison estimates M and still uses this turn's discovered D");
    native::scene_motion_comparison = 0;
    present(Mode::READY, Tags::PAIR);
  }
  reach(Mode::READY, "ordinary D recovers after the tagged pair");
  present(Mode::UNTRACKED);
  reach(Mode::READY, "ordinary protection recovers after an unknown submission");
  present(Mode::FLAT);
  reach(Mode::READY, "valid depth recovers after a flat source");
  const auto retired = native::present_streams.at(&output).ordinary_depth_owner;
  scene::SetEnabled(false);
  present(Mode::OFF);
  Check(retired && !retired->current.load(), "the old generation cannot authorize a reader after disable");
  camera::observer.RemoveList(reinterpret_cast<uintptr_t>(geometry.list.Get()));
  geometry = Geometry(gpu, size, true);
  probe.expected = DXGI_FORMAT_R32G8X24_TYPELESS;
  readback = gpu.CreateTextureTransfer(geometry.depth.Get());
  scene::SetEnabled(true);
  reach(Mode::READY, "reactivated discovery must reacquire D from new producer submissions");
  Check(retired != native::present_streams.at(&output).ordinary_depth_owner, "restart uses a different live owner");

  Check(present(Mode::READY), "the next D32S8 draw can reuse the independent plane states");
#if defined(NR_NEXUS_DEV_CONTROL)
  {
    const auto& current = native::present_streams.at(&output);
    const auto& receipt = current.present_work.depth.last_armed;
    Check(receipt.frame.epoch == current.temporal_epoch && receipt.frame.sequence == current.application_sequence
              && receipt.producer && receipt.submitted && !receipt.invalid_window && receipt.seal
              && receipt.registered && receipt.forwarded && receipt.confirmed,
          "the armed D32S8 interval has its own matching reader receipt");
  }
#endif
  {
    // The original stencil remains in COPY_SOURCE while the private depth
    // reader transitions plane zero. Read both after the actual NR submission.
    const native::InjectedCommandScope injected;
    Check(SUCCEEDED(gpu.allocator->Reset()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
          "reopen for original D32S8 readback");
    const auto desc = geometry.depth->GetDesc();
    d3d12_test::TextureTransfer stencil{};
    gpu.device->GetCopyableFootprints(&desc, 1, 1, 0, &stencil.footprint, &stencil.rows, &stencil.row_bytes,
                                      &stencil.allocation_bytes);
    Check(stencil.row_bytes == size && stencil.rows == size, "D32S8 plane one is stencil");
    stencil.readback = gpu.Buffer(stencil.allocation_bytes, D3D12_HEAP_TYPE_READBACK);
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = geometry.depth.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 1};
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = stencil.readback.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = stencil.footprint};
    gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    auto original = gpu.CreateTextureTransfer(geometry.depth.Get());
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {geometry.depth.Get(), 0, D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                          D3D12_RESOURCE_STATE_COPY_SOURCE};
    gpu.list->ResourceBarrier(1, &barrier);
    gpu.RecordTextureReadback(geometry.depth.Get(), original);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    gpu.list->ResourceBarrier(1, &barrier);
    submit();
    Check(gpu.ReadTexture(original) == gpu.ReadTexture(readback), "the original and private float planes agree pixel-for-pixel");
    const auto bytes = gpu.ReadTexture(stencil);
    for (UINT i = 0; i < size * size; ++i) {
      Check(bytes[i] == (i % size < size / 2 ? 0x17 : 0xe3), "the game stencil survives the depth reader unchanged");
    }
  }

  geometry.split = true;
  Check(present(Mode::READY), "D32S8 from separately submitted lists reaches the current NR consumer without a private copy");
#if defined(NR_NEXUS_DEV_CONTROL)
  {
    const auto& receipt = native::present_streams.at(&output).present_work.depth.last_armed;
    Check(receipt.tail_draws == ::scene_feed::live_policy::kMinSceneDraws && receipt.tail_directions == 2
              && receipt.tail_written && !receipt.foreign_depth
              && receipt.tail_state == (D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
          "the submitted depth tail joins geometry and state from different recordings");
    Check(receipt.borrowed && receipt.confirmed && !receipt.producer && !receipt.registered && !receipt.forwarded,
          "the borrowed DSV is never counted as a private copy");
  }
#endif
  geometry.split = false;
  const auto before_warming = receipts;
  for (unsigned i = 0; i < 12 && !native::present_streams.at(&output).ordinary_depth_pause; ++i) {
    present(Mode::WARM);
  }
  const auto& paused = native::present_streams.at(&output);
  Check(receipts > before_warming && paused.ordinary_depth_pause && !paused.ordinary_depth_owner
            && !paused.standalone_camera_token && !camera::observer.DepthArmed(),
        "unconsumed WARMING snapshots do not extend the watch");
  const auto remaining = paused.ordinary_depth_pause;
  present(Mode::WARM);
  Check(!probe.observed && native::present_streams.at(&output).ordinary_depth_pause + 1 == remaining,
        "the ordinary retry interval has no private D submissions");
  reach(Mode::READY, "ordinary D recovers after a bounded observation pause");

  // The same decoded PTS can reach two different physical backbuffers.
  // Only the first delivery advances the tagged source and publishes its edit.
  auto& media = addon::temporal_media::registry;
  const auto decoder = media.Open(key, 0);
  for (const bool repeated : {false, true}) {
    const auto before = native::present_streams.at(&output).base_frame_clock;
    geometry.Submit(gpu, back(), 0);
    finish();
    Check(media.Decoded(decoder, addon::temporal_media::Resource{output.get_current_back_buffer().handle},
              {.time = {.ticks = 1, .denominator = 24}, .aperture = {.width = size, .height = size}, .public_pts = true}),
          "decoded body reaches the current backbuffer");
    probe.observed = 0;
    event();
    const auto& stream = native::present_streams.at(&output);
    const auto& clock = stream.base_frame_clock;
    const auto& picture = stream.temporal_media_source;
    Check(picture.associated && picture.repeated == repeated && !probe.observed
              && stream.temporal_source_new == !repeated && stream.temporal_delivery.edited == !repeated
              && native::present_frame_policy::SameProducer(clock.frame, picture.frame.source)
              && clock.frame.sequence == picture.frame.source.sequence && clock.claims == before.claims + !repeated
              && clock.outputs == before.outputs + !repeated,
          "ordinary media keeps its own submitted frame identity and cannot claim a repeat or game depth");
    native::OnFinishPresent(&output.queue, &output);
    swap();
  }
  media.Close(key);

  native::enabled = false;
  addon::sr::enabled = true;
  reach(Mode::SR, "SR-only selection must resolve the genuine current reader");
  Check(present(Mode::SR, Tags::MOTION), "an accepted SL M still permits the current SR depth read");
  native::independent_fg_enabled.store(1);
  Check(present(Mode::SR), "an unattached Auto request preserves the current ordinary SR depth reader");
  native::independent_fg_enabled.store(0);
  const auto last_owner = native::present_streams.at(&output).ordinary_depth_owner;
  {
    addon::RuntimeLock lock(native::runtime_mutex);
    native::RetirePresentStream(&output, true);
  }
  Check(last_owner && !last_owner->current.load() && !native::present_streams.at(&output).ordinary_depth_owner
            && !camera::observer.DepthArmed() && !native::standalone_camera_queue_order.load(),
        "retaining the stream for source observation revokes the ordinary depth lease");
  session.active = false;
  Check(cleanup(), "ordinary depth private work retires");
  Check(!camera::observer.DepthArmed() && !native::standalone_camera_queue_order.load()
            && SUCCEEDED(gpu.device->GetDeviceRemovedReason()), "ordinary owner and device remain clean");
  std::cout << "ordinary_scene_depth totals frames=" << frame << " confirmed_reads=" << receipts
            << " verified_nr_writes=" << nr_writes << " sr=offered_only" << std::endl;
}

}  // namespace ordinary_depth_dx12_cases
