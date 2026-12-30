/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in the host GUI fixture to share its real composition chain and
// mock presenter. The color transform is a known GPU marker, not a model.
struct TestHdrOutput final : backend::HdrOutputDx12 {
  ULONG references = 1;
  backend::HdrTargetDx12 target;
  backend::VideoFrameDx12 last;
  ComPtr<ID3D12DescriptorHeap> rtv;
  ComPtr<ID3D12Fence> producer;
  uint64_t signal = 0;
  UINT records = 0, submissions = 0, presentations = 0, retirements = 0;
  bool fail = false;
  backend::HdrHostGuiFrameDx12 layer_frame;
  UINT separated = 0;

  ULONG AddRef() noexcept override { return ++references; }
  ULONG Release() noexcept override { return --references; }
  backend::HdrTargetDx12 Target() const noexcept override { return target; }
  HRESULT Record(const backend::VideoFrameDx12& frame, backend::HdrEdit* edit) noexcept override {
    if (!frame.input || !frame.output || !frame.commands || !edit || frame.input == frame.output) return E_INVALIDARG;
    const auto source = frame.input->GetDesc();
    const auto output = frame.output->GetDesc();
    if (source.Width != output.Width || source.Height != output.Height || output.Format != target.format
        || !(output.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return E_INVALIDARG;
    ++records;
    last = frame;
    if (fail) return E_ABORT;
    *edit = {.peak_nits = 865.f, .reset = true};
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {frame.output, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET}};
    const auto handle = rtv->GetCPUDescriptorHandleForHeapStart();
    ComPtr<ID3D12Device> device;
    if (FAILED(frame.commands->GetDevice(IID_PPV_ARGS(&device)))) return E_FAIL;
    device->CreateRenderTargetView(frame.output, nullptr, handle);
    constexpr float marker[]{2.f, 0.f, 0.f, 1.f};
    frame.commands->ResourceBarrier(1, &barrier);
    frame.commands->ClearRenderTargetView(handle, marker, 0, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    frame.commands->ResourceBarrier(1, &barrier);
    return S_OK;
  }
  void Submitted(ID3D12Fence* fence, uint64_t value) noexcept override {
    ++submissions;
    producer = fence;
    signal = value;
  }
  void Presented(HRESULT) noexcept override { ++presentations; }
  void RetireBuffers() noexcept override {
    // The final tail covers the physical flip queued after the producer.
    if (producer && producer->GetCompletedValue() > signal) {
      ++retirements;
    }
  }
};

struct HdrDelivery : Delivery {
  TestHdrOutput output;
  DXGI_COLOR_SPACE_TYPE source_space = DXGI_COLOR_SPACE_CUSTOM, resized_space = DXGI_COLOR_SPACE_CUSTOM;
  backend::CreateWindowDx12Fn open = nullptr;
  HRESULT signal_error = S_OK;
  backend::WindowFrameDx12 delivered;
};

void CheckHdrTransport12(dxgi::CreateFrontendDx12 create, HdrDelivery& delivery) {
  using d3d12_test::Check;
  constexpr auto R8 = DXGI_FORMAT_R8G8B8A8_UNORM;
  constexpr auto R10 = DXGI_FORMAT_R10G10B10A2_UNORM;
  constexpr auto FP16 = DXGI_FORMAT_R16G16B16A16_FLOAT;
  constexpr auto PQ = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  constexpr auto LINEAR = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  auto application = *create.window.description;
  application.Format = R8;
  create.window.description = &application;
  create.abi_version = backend::HDR_TRANSPORT_FRONTEND_ABI_VERSION;
  create.transport_only = true;
  auto& hdr = delivery.output;
  const auto records = hdr.records;
  ComPtr<IDXGISwapChain4> frontend;
  void* owner = nullptr;
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::READY,
        "DX12 standby HDR transport");
  backend::HdrTargetDx12 target;
  UINT size = sizeof(target);
  const auto attached = [&] { return frontend->GetPrivateData(backend::HDR_OUTPUT_DXGI, &size, &target); };
  DXGI_SWAP_CHAIN_DESC1 source{}, physical{};
  Check(attached() == DXGI_ERROR_NOT_FOUND && frontend->Present(0, 0) == S_OK && hdr.records == records
            && frontend->ResizeBuffers(0, 8, 8, R10, 0) == S_OK && frontend->SetColorSpace1(PQ) == S_OK
            && frontend->Present(0, 0) == S_OK && delivery.source_space == PQ && hdr.records == records,
        "DX12 compatible SDR and native PQ stay direct");
  DXGI_HDR_METADATA_HDR10 metadata{.MaxMasteringLuminance = 1000};
  backend::HdrMetadataOutputDxgi direct{}, converted{};
  const auto read_metadata = [&](backend::HdrMetadataOutputDxgi& state) {
    UINT bytes = sizeof(state);
    return frontend->GetPrivateData(backend::HDR_METADATA_OUTPUT_DXGI, &bytes, &state);
  };
  Check(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata) == S_OK
            && read_metadata(direct) == S_OK && direct.color_space == PQ && direct.accepted == 1
            && frontend->ResizeBuffers(0, 8, 8, FP16, 0) == S_OK && attached() == S_OK
            && frontend->GetDesc1(&source) == S_OK && source.Format == FP16
            && delivery.physical->GetDesc1(&physical) == S_OK && physical.Format == R10
            && frontend->Present(0, 0) == S_OK && hdr.records == records + 1 && hdr.last.color_space == LINEAR
            && delivery.resized_space == PQ && delivery.result == backend::WindowResult::READY,
        "DX12 FP16 activates one linear-to-PQ pass on the ten-bit receiver");
  Check(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata) == S_OK
            && read_metadata(converted) == S_OK && converted.color_space == PQ && converted.format == R10
            && converted.generation != direct.generation && converted.accepted == direct.accepted,
        "DX12 scRGB metadata is not credited as delivered native PQ metadata");
  ComPtr<ID3D12Resource> held;
  Check(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&held))) && held->GetDesc().Format == FP16
            && frontend->ResizeBuffers(0, 8, 8, R8, 0) == DXGI_ERROR_INVALID_CALL && attached() == S_OK,
        "DX12 rejected resize keeps the previous transport");
  held.Reset();
  Check(frontend->SetColorSpace1(PQ) == S_OK && frontend->ResizeBuffers(0, 8, 8, R10, 0) == S_OK
            && attached() == DXGI_ERROR_NOT_FOUND && frontend->Present(0, 0) == S_OK && delivery.source_space == PQ
            && hdr.records == records + 1 && frontend->ResizeBuffers(0, 8, 8, R8, 0) == S_OK
            && delivery.resized_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
        "DX12 restores direct pre-signalled PQ then SDR");
  frontend.Reset();
  create.hdr = nullptr;
  create.resolve_fsr_hudless = +[](IDXGISwapChain4*, const backend::WindowFrameDx12*, backend::FsrHudlessDx12*) noexcept {
    return false;
  };
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::INVALID_INPUT,
        "DX12 transport requires an output owner");
  create.transport_only = false;
  application.Format = FP16;
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::READY
            && attached() == DXGI_ERROR_NOT_FOUND && frontend->Present(0, 0) == S_OK
            && delivery.source_space == LINEAR && delivery.physical->GetDesc1(&physical) == S_OK
            && physical.Format == FP16 && hdr.references == 1, "DX12 resolver-only ABI retains native scRGB");
  std::printf("hdr_transport12 standby=1 fp16_pq=1 rollback=1 native_pq=1 native_fp16=1\n");
}

// Real frontend/capture/fence test; the renderer substitute records one known
// HDR draw, then copies marker colors into its three caller-owned resources.
void CheckHdrHostGuiFrontend12(d3d12_test::Gpu& gpu, dxgi::CreateFrontendDx12 create) {
  using d3d12_test::Check;
  HdrDelivery delivery;
  auto& hdr = delivery.output;
  const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
  Check(SUCCEEDED(gpu.device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&hdr.rtv))), "GUI HDR marker RTV");
  delivery.open = create.functions.create;
  create.window.observer_context = create.callbacks.context = static_cast<Delivery*>(&delivery);
  create.abi_version = backend::HDR_HOST_GUI_FRONTEND_ABI_VERSION;
  create.hdr = &hdr;
  create.record_hdr_host_gui = +[](backend::HdrOutputDx12* output, const backend::HdrHostGuiFrameDx12* layer,
                                      backend::HdrHostGuiResultDx12* result) noexcept -> HRESULT {
    auto& probe = *static_cast<TestHdrOutput*>(output);
    ++probe.separated;
    probe.layer_frame = *layer;
    if (!layer->clean_input || !layer->source_gui || layer->clean_input == layer->full.input
        || !backend::IsLinearHdrHostGui(layer->linear_gui) || layer->gui_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
        || layer->source_gui->GetDesc().Format != DXGI_FORMAT_R16G16B16A16_FLOAT) return E_INVALIDARG;
    auto clean = layer->full;
    clean.input = layer->clean_input;
    const auto recorded = probe.Record(clean, &result->edit);
    if (FAILED(recorded)) return recorded;
    backend::CopyVideoColor(clean.commands, clean.output, layer->clean_hdr);
    backend::CopyVideoColor(clean.commands, layer->source_gui, layer->linear_gui);
    result->linear_gui_recorded = true;
    return S_OK;
  };
  create.functions.create = +[](const backend::CreateWindowDx12* window, void** receiver, IDXGISwapChain4** output) noexcept {
    auto& state = *static_cast<HdrDelivery*>(static_cast<Delivery*>(window->observer_context));
    const auto status = state.open(window, receiver, output);
    if (status == backend::WindowResult::READY && FAILED(state.physical->SetPrivateData(backend::HOST_GUI_SEPARATE_FP16_DXGI,
          sizeof(backend::HOST_GUI_SEPARATE_FP16_DXGI_VERSION), &backend::HOST_GUI_SEPARATE_FP16_DXGI_VERSION)))
      return backend::WindowResult::FAILED;
    return status;
  };
  create.callbacks.prepare = +[](const dxgi::Dx12SourceFrame*, backend::WindowFrameDx12* frame, void*) noexcept {
    frame->enabled = true; return true;
  };
  create.functions.prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
    auto& state = *static_cast<HdrDelivery*>(static_cast<Delivery*>(owner));
    state.delivered = *frame;
    receipt->result = backend::WindowResult::READY;
    return receipt->result;
  };
  ComPtr<IDXGISwapChain4> frontend;
  void* owner = nullptr;
  auto invalid = create;
  invalid.record_hdr_host_gui = nullptr;
  Check(NexusTemporalCreateFrontendDx12(&invalid, &owner, &frontend) == backend::WindowResult::INVALID_INPUT,
        "new ABI requires the advertised callback");
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::READY, "DX12 split HDR frontend");
  ComPtr<ID3D12Resource> app;
  Check(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&app))), "actual logical B");
  auto clean = gpu.Texture(8, 8, app->GetDesc().Format);
  auto layer = gpu.Texture(8, 8, DXGI_FORMAT_R16G16B16A16_FLOAT);
  gpu.Write(app.Get(), 0x31); gpu.Write(clean.Get(), 0x42); gpu.Write(layer.Get(), 0x00); gpu.Submit();
  ComPtr<ID3D12Fence> producer, reader;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&producer)))
        && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&reader)))
        && SUCCEEDED(gpu.queue->Signal(producer.Get(), 1)), "actual GUI producer and reader");
  const backend::HostGuiFrameDx12 captured{.draw = {.frontend = frontend.Get(), .queue = gpu.queue.Get(), .complete_base = app.Get()},
      .clean_fx = clean.Get(), .layer = layer.Get(), .producer_fence = producer.Get(), .reader_fence = reader.Get(), .value = 1};
  const auto ticket = dxgi::ObserveHostGuiDx12(&captured.draw);
  Check(ticket != 0 && dxgi::PublishHostGuiDx12(ticket, &captured), "SDR clean capture survives a different HDR target format");
  delivery.present_result = DXGI_ERROR_WAS_STILL_DRAWING;
  Check(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING && hdr.records == 1 && hdr.separated == 1,
        "converted clean source reaches original HDR recording once");
  const auto& actual = delivery.delivered;
  Check(actual.final_color == hdr.layer_frame.clean_hdr && actual.ui == hdr.layer_frame.linear_gui
        && actual.complete_base == hdr.layer_frame.full.output && actual.complete_base != actual.final_color
        && actual.producer_fence == hdr.producer.Get() && actual.producer_value == hdr.signal
        && actual.color_space == hdr.target.color_space && actual.premultiplied_ui,
        "converted layer and complete B share the exact producer receipt");
  delivery.present_result = S_OK;
  Check(frontend->Present(0, 0) == S_OK && hdr.records == 1 && hdr.separated == 1, "retry never reconverts clean HDR");
  Check(SUCCEEDED(reader->SetEventOnCompletion(1, nullptr)), "original GUI input reader retired by renderer queue");
  gpu.ExpectPixels(hdr.last.input, 0x42);
  Check(frontend->Present(0, 0) == S_OK && hdr.records == 2 && hdr.separated == 1
        && delivery.delivered.ui == nullptr && delivery.delivered.complete_base == delivery.delivered.final_color,
        "without a fresh layer, full B is converted once by the old route");
  app.Reset(); frontend.Reset();
  Check(hdr.references == 1, "split HDR frontend releases its callback owner");
  std::printf("hdr_host_gui_warp converted=%u total=%u retry_reused=1 missing_layer=full\n", hdr.separated, hdr.records);
}

void CheckHdrFrontendDelivery(d3d12_test::Gpu& gpu, dxgi::CreateFrontendDx12 create, bool paced) {
  using d3d12_test::Check;
  constexpr auto SDR = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  constexpr auto PQ = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  constexpr auto LINEAR = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  HdrDelivery delivery;
  auto& hdr = delivery.output;
  TestVideoOutput video;
  delivery.vfg = paced;
  if (paced) {
    hdr.target = {.format = DXGI_FORMAT_R16G16B16A16_FLOAT, .color_space = LINEAR};
    create.video = &video;
  }
  const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
  Check(SUCCEEDED(gpu.device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&hdr.rtv))), "HDR fixture RTV");
  create.window.observer_context = static_cast<Delivery*>(&delivery);
  create.callbacks.context = create.window.observer_context;
  create.abi_version = backend::HDR_FRONTEND_ABI_VERSION;
  create.callbacks.prepare = +[](const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void* context) noexcept {
    auto& state = *static_cast<HdrDelivery*>(static_cast<Delivery*>(context));
    state.source_space = source->color_space;
    // A guide callback cannot replace the submitted HDR base with stale SDR.
    frame->complete_base = frame->final_color = frame->ui = source->closed_color;
    frame->media = {.identified = true, .interpolation_ui_known = true, .interpolation_ui = source->closed_color};
    frame->producer_fence = nullptr;
    frame->color_space = source->color_space;
    frame->enabled = true;
    return true;
  };
  create.functions.prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
    const auto& output = static_cast<HdrDelivery*>(static_cast<Delivery*>(owner))->output;
    const bool valid = frame->enabled && frame->complete_base == output.last.output && frame->final_color == output.last.output
        && !frame->ui && !frame->media.interpolation_ui && frame->media.identified
        && frame->color_space == output.target.color_space && frame->minimum_luminance == 0.f
        && frame->maximum_luminance == 865.f && frame->discontinuity && frame->producer_fence
        && frame->producer_fence == output.producer.Get() && frame->producer_value == output.signal;
    receipt->result = (valid ? backend::WindowResult::READY : backend::WindowResult::INVALID_INPUT);
    return receipt->result;
  };
  create.functions.end_resize = +[](void* owner, DXGI_COLOR_SPACE_TYPE space) noexcept {
    static_cast<HdrDelivery*>(static_cast<Delivery*>(owner))->resized_space = space;
    return backend::WindowResult::READY;
  };
  ComPtr<IDXGISwapChain4> frontend;
  void* owner = nullptr;
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::INVALID_INPUT,
        "HDR ABI requires a transform even when video is present");
  create.hdr = &hdr;
  if (!paced) {
    auto unsupported = create;
    unsupported.functions.create = +[](const backend::CreateWindowDx12*, void**, IDXGISwapChain4**) noexcept {
      return backend::WindowResult::INVALID_INPUT;
    };
    Check(NexusTemporalCreateFrontendDx12(&unsupported, &owner, &frontend) == backend::WindowResult::INVALID_INPUT
              && !owner && !frontend && hdr.references == 1, "owner rejection allows retrying the original output path");
    delivery.open = create.functions.create;
    unsupported.functions.create = +[](const backend::CreateWindowDx12* window, void** receiver, IDXGISwapChain4** output) noexcept {
      namespace xe = backend::standalone_xefg_output;
      auto& state = *static_cast<HdrDelivery*>(static_cast<Delivery*>(window->observer_context));
      const auto result = state.open(window, receiver, output);
      if (result != backend::WindowResult::READY) return result;
      const backend::XeFGHandoffDx12 handoff{.select_base = +[](void*) noexcept { return false; }};
      const xe::ResizeBuffersRouteDx12 resize{
          .begin = +[](void*) noexcept { return S_OK; },
          .resize = +[](void*, UINT, UINT, UINT, DXGI_FORMAT, UINT) noexcept { return E_UNEXPECTED; }};
      const xe::OutputChangeRouteDx12 change{
          .set_color_space = +[](void* context, DXGI_COLOR_SPACE_TYPE) noexcept {
            return static_cast<HdrDelivery*>(static_cast<Delivery*>(context))->signal_error;
          }};
      if (FAILED(state.physical->SetPrivateData(backend::XEFG_SELECT_BASE_DXGI, sizeof(handoff), &handoff))
          || FAILED(state.physical->SetPrivateData(xe::RESIZE_BUFFERS_ROUTE_DXGI, sizeof(resize), &resize))
          || FAILED(state.physical->SetPrivateData(xe::OUTPUT_CHANGE_ROUTE_DXGI, sizeof(change), &change))) {
        return backend::WindowResult::FAILED;
      }
      return result;
    };
    for (auto error : {DXGI_ERROR_UNSUPPORTED, DXGI_ERROR_DEVICE_REMOVED, E_ABORT}) {
      delivery.signal_error = error;
      const auto expected = (error == DXGI_ERROR_UNSUPPORTED ? backend::WindowResult::INVALID_INPUT : backend::WindowResult::FAILED);
      Check(NexusTemporalCreateFrontendDx12(&unsupported, &owner, &frontend) == expected
                && !owner && !frontend && hdr.references == 1, "only unsupported HDR signals allow SDR fallback");
    }
    hdr.target.color_space = LINEAR;
    Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::INVALID_INPUT
              && !owner && !frontend && hdr.references == 1, "an incompatible physical format and transfer cannot attach");
    hdr.target.color_space = PQ;
  }
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::READY
            && hdr.references == 2, "HDR virtual output");
  DXGI_SWAP_CHAIN_DESC1 logical{}, physical{};
  backend::HdrTargetDx12 target;
  UINT bytes = sizeof(target), flags = 0;
  Check(frontend->GetDesc1(&logical) == S_OK && logical.Format == DXGI_FORMAT_B8G8R8A8_UNORM
            && logical.Width == 8 && logical.Height == 8 && delivery.physical->GetDesc1(&physical) == S_OK
            && physical.Format == hdr.target.format && physical.Width == (paced ? 16u : 8u)
            && frontend->GetPrivateData(backend::HDR_OUTPUT_DXGI, &bytes, &target) == S_OK
            && target.format == physical.Format && target.color_space == hdr.target.color_space,
        "logical SDR and physical HDR descriptors");
  bool format_rejected = false;
  const backend::HdrTargetDx12 other_target{.format = target.format == DXGI_FORMAT_R10G10B10A2_UNORM
      ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R10G10B10A2_UNORM,
      .color_space = target.color_space == PQ ? LINEAR : PQ};
  Check(backend::CheckHdrOutput(delivery.physical.Get(), other_target, &format_rejected) == DXGI_ERROR_UNSUPPORTED
      && format_rejected, "a real mismatched HDR physical descriptor is a format-specific refusal");
  auto invalid_target = target;
  invalid_target.color_space = SDR;
  Check(backend::CheckHdrOutput(delivery.physical.Get(), invalid_target, &format_rejected) == E_INVALIDARG
      && !format_rejected, "an invalid caller contract is not evidence for an alternate physical format");
  for (auto space : {SDR, PQ, LINEAR}) {
    Check(frontend->CheckColorSpaceSupport(space, &flags) == S_OK && flags == DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT,
          "virtual source support follows the transform, not the physical format");
  }
  Check(frontend->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709, &flags) == S_OK && !flags
            && FAILED(frontend->SetColorSpace1(DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709))
            && FAILED(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, 0, nullptr)),
        "HDR rejects unsupported encodings and malformed metadata");
  ComPtr<ID3D12Resource> app, back;
  Check(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&app))) && app->GetDesc().Format == logical.Format
            && SUCCEEDED(delivery.physical->GetBuffer(0, IID_PPV_ARGS(&back))) && back != app, "separate application RTV");
  gpu.Write(app.Get(), 0x42);
  gpu.Submit();
  const backend::HostGuiDrawDx12 draw{.frontend = frontend.Get(), .queue = gpu.queue.Get(), .complete_base = app.Get()};
  Check(!dxgi::ObserveHostGuiDx12(&draw) && frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && !hdr.records,
        "TEST presents never convert the composited GUI");
  delivery.present_result = DXGI_ERROR_WAS_STILL_DRAWING;
  Check(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
            && delivery.result == backend::WindowResult::READY && delivery.source_space == SDR
            && hdr.last.color_space == SDR && hdr.last.input->GetDesc().Format == (paced ? DXGI_FORMAT_R8G8B8A8_UNORM : logical.Format)
            && (paced ? hdr.last.input == video.last.output && hdr.last.output != back.Get() : hdr.last.output == back.Get()),
        "post-VSR or direct HDR is fenced before FG with source identity intact");
  delivery.present_result = S_OK;
  Check(!dxgi::ObserveHostGuiDx12(&draw) && frontend->Present(1, 0) == S_OK && hdr.records == 1
            && hdr.submissions == 1 && hdr.presentations == 2 && video.records == static_cast<UINT>(paced),
        "one HDR conversion across retries");
  gpu.ExpectPixels(hdr.last.input, 0x42);
  const auto readback = gpu.CreateTextureTransfer(hdr.last.output);
  gpu.Transition(hdr.last.output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(hdr.last.output, readback);
  gpu.Transition(hdr.last.output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  gpu.Submit();
  const auto pixels = gpu.ReadTexture(readback);
  const uint64_t first = (paced ? 0x3c00000000004000ull : 0xc00003ffull);
  const size_t stride = (paced ? 8u : 4u);
  for (size_t offset = 0; offset < pixels.size(); offset += stride) {
    Check(std::memcmp(pixels.data() + offset, &first, stride) == 0, "physical or slot-owned HDR marker");
  }
  app.Reset();
  back.Reset();
  if (paced) {
    video.scale = 1;
    Check(frontend->ResizeBuffers(2, 12, 6, DXGI_FORMAT_R8G8B8A8_UNORM, 0) == S_OK
              && delivery.resized_space == LINEAR, "scRGB survives input resize");
    hdr.fail = true;
    Check(frontend->Present(0, 0) == E_ABORT && video.submissions == 2 && !video.fence && !video.value
              && hdr.submissions == 1 && hdr.presentations == 2, "abandoned conversion discards the recorded video tail");
    hdr.fail = false;
    Check(frontend->Present(0, 0) == S_OK && hdr.submissions == 2 && delivery.result == backend::WindowResult::READY,
          "HDR recovers after a failed recording");
    backend::VideoHostColorDxgi route;
    backend::ApplicationFrameIdentityDxgi source;
    UINT route_size = sizeof(route), source_size = sizeof(source);
    Check(frontend->GetPrivateData(backend::VIDEO_HOST_COLOR_DXGI, &route_size, &route) == S_OK
              && frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &source_size, &source) == S_OK
              && SUCCEEDED(frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&app))) && route.run,
          "host video remains available alongside HDR");
    const auto previous = video.records;
    gpu.Write(app.Get(), 0x11);
    gpu.Submit();
    Check(route.run(frontend.Get(), source, app.Get()) == S_OK, "early video turn");
    gpu.Write(app.Get(), 0x91);
    gpu.Submit();
    Check(frontend->Present(0, 0) == S_OK && video.records == previous + 1 && hdr.submissions == 3,
          "late application effects reach HDR without repeating video");
    gpu.ExpectPixels(hdr.last.input, 0x91);
    app.Reset();
  } else {
    Check(frontend->SetColorSpace1(PQ) == S_OK && frontend->ResizeBuffers(2, 12, 6, DXGI_FORMAT_R10G10B10A2_UNORM, 0) == S_OK
              && frontend->Present(0, 0) == S_OK && hdr.last.color_space == PQ && delivery.resized_space == PQ,
          "native PQ signalled before the ten-bit resize is not treated as SDR");
    DXGI_HDR_METADATA_HDR10 metadata{};
    metadata.MaxMasteringLuminance = 1000;
    Check(SUCCEEDED(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata)),
          "matching native PQ metadata is forwarded");
    Check(frontend->ResizeBuffers(2, 8, 8, DXGI_FORMAT_R16G16B16A16_FLOAT, 0) == S_OK
              && frontend->Present(0, 0) == S_OK && hdr.last.color_space == LINEAR && delivery.resized_space == PQ,
          "native FP16 keeps linear input and a PQ physical output");
    Check(frontend->ResizeBuffers(2, 8, 8, DXGI_FORMAT_B8G8R8A8_UNORM, 0) == S_OK
              && frontend->Present(0, 0) == S_OK && hdr.last.color_space == SDR && delivery.resized_space == PQ,
          "resuming SDR does not inherit the previous native HDR input");
  }
  frontend.Reset();
  Check(hdr.references == 1 && hdr.retirements >= 2, "HDR release follows actual queue completion");
  std::printf("hdr_frontend12 format=%u paced=%u records=%u submitted=%u presented=%u\n",
              static_cast<unsigned>(physical.Format), static_cast<unsigned>(paced), hdr.records, hdr.submissions, hdr.presentations);
  if (!paced) {
    CheckHdrHostGuiFrontend12(gpu, create);
    CheckHdrTransport12(create, delivery);
  }
}
